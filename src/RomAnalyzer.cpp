#include "RomAnalyzer.h"
#include "BootEmulator.h"
#include "TaskProgress.h"
#include "../templates/android_ndk/app/src/main/cpp/n64_boot.h"

#include <mutex>
#include <fstream>
#include <iomanip>
#include <sstream>
#include <set>
#include <map>
#include <iterator>
#include <algorithm>
#include <array>
#include <cstring>
#include <unordered_map>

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
    header_.cic = n64boot::detectCic(data, size);
    header_.loadAddress = n64boot::loadAddress(header_.entryPoint, header_.cic);
    return true;
}

// ---- Deteccion generica de codigo ------------------------------------------------------------
// Secciones sin comprimir: grupos de `jr ra` en la ROM; su direccion virtual es la que hace caer mas
// destinos `jal` en comienzos de funcion, y sus limites en ROM salen de las referencias de carga del juego.
// Bloques comprimidos (MIO0 / Yay0 / Yaz0 / RZIP): solo se informa de los que parecen contener codigo.
namespace
{
    constexpr uint32_t kJrRaWord = 0x03E00008u;

    struct Bytes
    {
        const uint8_t* d; size_t n;
        uint32_t word(size_t off) const
        {
            return (static_cast<uint32_t>(d[off]) << 24) | (static_cast<uint32_t>(d[off + 1]) << 16) |
                   (static_cast<uint32_t>(d[off + 2]) << 8) | static_cast<uint32_t>(d[off + 3]);
        }
    };

    // Direcciones donde puede haber codigo: KSEG0 o las dos zonas que GoldenEye y Perfect Dark mapean con la TLB
    // (0x70000000: el segmento de arranque; 0x7F000000: el codigo del juego, que se carga por paginas)
    constexpr uint32_t kPagedBase = 0x7F000000u, kPagedEnd = 0x7F800000u;
    bool isPaged(uint32_t vram) { return vram >= kPagedBase && vram < kPagedEnd; }
    bool isCodeRange(uint64_t vram, uint64_t end)
    {
        return (vram >= 0x80000400u && end <= 0x80800000u) || (vram >= 0x70000400u && end <= 0x70800000u) ||
               (vram >= kPagedBase && end <= kPagedEnd);
    }
    // Destino de un `jal` situado en `from`: los 4 bits altos son los de quien llama
    uint32_t jumpTarget(uint32_t from, uint32_t insn) { return (from & 0xF0000000u) | ((insn & 0x03FFFFFFu) << 2); }

    bool isPrologue(uint32_t w) { return (w >> 16) == 0x27BDu && (w & 0x8000u) != 0; }  // addiu sp, sp, -N

    // Algunos compiladores cargan un global antes de abrir la pila (`lui; lbu; lui; addiu sp`): la funcion empieza en el
    // destino de la llamada y no en el prologo. Cortada ahi, la entrada quedaba interpretada y se saltaba los ganchos
    // (osContGetReadData de Wipeout 64: sin mando)
    template <typename Word> void dropLatePrologues(std::set<uint32_t>& entries, const std::set<uint32_t>& called, Word word)
    {
        for (uint32_t target : called)
        {
            if (!entries.count(target)) continue;
            for (uint32_t at = target; at < target + 20u; at += 4u)
            {
                if (at > target && entries.count(at))
                {
                    if (!called.count(at) && isPrologue(word(at))) entries.erase(at);
                    break;
                }
                const uint32_t insn = word(at);
                if ((insn >> 26) == 2u || ((insn >> 26) == 0u && (insn & 0x3Fu) == 0x08u) || (insn >> 16) == 0x1000u) break;
            }
        }
    }

    // Palabra decodificable como instruccion MIPS III de la N64
    bool isValidInstruction(uint32_t w)
    {
        const uint32_t op = w >> 26, rs = (w >> 21) & 0x1Fu, rt = (w >> 16) & 0x1Fu, funct = w & 0x3Fu;
        switch (op)
        {
            case 0:  return !(funct == 1 || funct == 5 || funct == 10 || funct == 11 || funct == 14 || funct == 21 ||
                              funct == 40 || funct == 41 || funct == 53 || funct == 55 || funct == 57 || funct == 61);
            case 1:  return rt <= 3 || (rt >= 8 && rt <= 14 && rt != 13) || (rt >= 16 && rt <= 19);
            case 16: return rs == 0 || rs == 4 || rs == 16;
            case 17: return rs <= 2 || (rs >= 4 && rs <= 6) || rs == 8 || rs == 16 || rs == 17 || rs == 20 || rs == 21;
            case 18: case 19: case 28: case 29: case 30: case 31: case 50: case 51: case 54: case 58: case 59: case 62: return false;
            default: return true;
        }
    }

    // La ROM se recorre entera buscando `jal`, y un dato con esa forma puede apuntar al medio de una funcion: cortada ahi
    // no llegaba a su retorno, no se recompilaba y quedaba vacia (el dibujo 3D de Wayne Gretzky's 3D Hockey). Solo se unen
    // los trozos si un salto cruza el corte y el conjunto es una funcion completa
    template <typename Word> void joinSplitFunctions(std::set<uint32_t>& entries, Word word)
    {
        for (auto it = entries.begin(); it != entries.end(); ++it)
        {
            const uint32_t start = *it;
            auto next = std::next(it);
            if (next == entries.end() || !isPrologue(word(start))) continue;
            uint32_t end = 0;
            for (uint32_t at = start; at < start + 0x8000u; at += 4u)
            {
                const uint32_t insn = word(at);
                if (insn == kJrRaWord) { end = at + 8u; break; }
                if (!isValidInstruction(insn) || (at > start && isPrologue(insn))) break;
            }
            if (!end || *next + 8u > end) continue;
            bool crosses = false, leaves = false;
            for (uint32_t at = start; at < end && !leaves; at += 4u)
            {
                const uint32_t insn = word(at), op = insn >> 26;
                uint32_t target = 0;
                if (op == 2u) target = jumpTarget(at, insn);
                else if (op == 1u || (op >= 4u && op <= 7u) || (op >= 20u && op <= 23u) || (op == 17u && ((insn >> 21) & 31u) == 8u))
                    target = at + 4u + static_cast<uint32_t>(static_cast<int32_t>(static_cast<int16_t>(insn & 0xFFFFu))) * 4u;
                else continue;
                leaves = target < start || target >= end;
                for (auto cut = next; cut != entries.end() && *cut < end; ++cut) crosses = crosses || (at < *cut) != (target < *cut);
            }
            if (!crosses || leaves) continue;
            while (next != entries.end() && *next < end) next = entries.erase(next);
        }
    }

    struct Cluster { size_t start = 0, firstPrologue = 0, textEnd = 0; };

    // Grupos de retornos separados solo por instrucciones validas
    // `origin`: donde empieza lo analizable (0x1000 en la ROM, 0 en un bloque descomprimido)
    std::vector<Cluster> findCodeClusters(const Bytes& rom, size_t origin = 0x1000, size_t minReturns = 8)
    {
        constexpr size_t kMaxGap = 0x8000;  // bytes entre dos `jr ra` de un mismo grupo
        std::vector<Cluster> clusters;
        size_t first = 0, last = 0, returns = 0, prologues = 0, firstPrologue = 0, lastInvalid = origin - 4, groupInvalid = 0;
        bool broken = false;
        auto close = [&]() {
            if (returns >= minReturns && prologues >= minReturns / 2)
            {
                Cluster c;
                c.textEnd = (std::min)(last + 8, rom.n);
                // Retroceder desde el primer retorno hasta la primera palabra no valida
                size_t s = first;
                while (s >= origin + 4 && (groupInvalid == origin - 4 || s - 4 > groupInvalid) && first - s < 0x4000 &&
                       isValidInstruction(rom.word(s - 4))) s -= 4;
                while (s < first && rom.word(s) == 0) s += 4;
                c.start = (std::max)(origin, s & ~static_cast<size_t>(15));
                c.firstPrologue = firstPrologue ? firstPrologue : c.start;
                clusters.push_back(c);
            }
            returns = prologues = 0; firstPrologue = 0;
        };
        size_t pendingPrologues = 0, pendingFirst = 0;
        for (size_t off = origin; off + 4 <= rom.n; off += 4)
        {
            const uint32_t w = rom.word(off);
            if (!isValidInstruction(w)) { lastInvalid = off; broken = true; pendingPrologues = 0; pendingFirst = 0; continue; }
            if (isPrologue(w)) { ++pendingPrologues; if (!pendingFirst) pendingFirst = off; }
            if (w != kJrRaWord) continue;
            if (returns && (broken || off - last > kMaxGap)) close();
            if (!returns) { first = off; groupInvalid = lastInvalid; }
            last = off; ++returns; broken = false;
            prologues += pendingPrologues; if (!firstPrologue) firstPrologue = pendingFirst;
            pendingPrologues = 0; pendingFirst = 0;
        }
        close();
        return clusters;
    }

    struct Vote { uint32_t base = 0, votes = 0, second = 0; };

    // Direccion virtual de `begin`: la que mas destinos JAL del bloque hace coincidir con comienzos de funcion
    Vote voteBase(const Bytes& code, size_t begin, size_t end, uint32_t alignment = 16)
    {
        std::vector<uint32_t> starts;
        std::set<uint32_t> targets;
        for (size_t off = begin; off + 4 <= end; off += 4)
        {
            const uint32_t w = code.word(off);
            if (isPrologue(w)) starts.push_back(static_cast<uint32_t>(off - begin));
            if ((w >> 26) == 3u) targets.insert(0x80000000u | ((w & 0x03FFFFFFu) << 2));
        }
        std::unordered_map<uint32_t, uint32_t> votes;
        for (uint32_t t : targets)
            for (uint32_t p : starts)
            {
                const uint32_t base = t - p;
                if (((base >= 0x80000000u && base < 0x80800000u) || (base >= 0x8EFF0000u && base < 0x8F800000u)) &&
                    (base & (alignment - 1u)) == 0) ++votes[base];
            }
        Vote best;
        for (const auto& v : votes)
        {
            if (v.second > best.votes || (v.second == best.votes && v.first < best.base)) { best.second = best.votes; best.votes = v.second; best.base = v.first; }
            else if (v.second > best.second) best.second = v.second;
        }
        // Los destinos se leen como si fueran de KSEG0: 0x8F...... es en realidad la zona paginada 0x7F...... (el
        // bloque analizado puede empezar algo antes de esa zona, con datos delante de su primera funcion)
        if (best.base >= 0x8EFF0000u) best.base -= 0x10000000u;
        return best;
    }

    bool confident(const Vote& v) { return v.votes >= 8 && v.votes >= 2 * v.second; }

    // Destinos JAL que caen en un comienzo de funcion si el bloque se carga en `base`
    uint32_t votesFor(const Bytes& code, uint32_t base)
    {
        std::set<uint32_t> targets;
        for (size_t off = 0; off + 4 <= code.n; off += 4)
        {
            const uint32_t w = code.word(off);
            if ((w >> 26) != 3u) continue;
            const uint32_t at = ((w & 0x03FFFFFFu) << 2) - (base & 0x0FFFFFFFu);  // posicion en el bloque
            if (at < code.n && at + 4 <= code.n && isPrologue(code.word(at))) targets.insert(at);
        }
        return static_cast<uint32_t>(targets.size());
    }

    // Pares {inicio, fin} de ROM que el juego usa para cargar bloques: dos palabras seguidas (tablas y
    // comandos de carga) o dos constantes lui/addiu cercanas (argumentos de una DMA)
    struct LoadRef { uint32_t start, end, precedingWord; };
    std::vector<LoadRef> findLoadReferences(const Bytes& rom)
    {
        std::vector<LoadRef> refs;
        auto plausible = [&](uint32_t a, uint32_t b) { return a >= 0x1000u && (a & 15u) == 0 && a < b && b <= rom.n && b - a <= 0x400000u; };
        for (size_t off = 0x1004; off + 8 <= rom.n; off += 4)
        {
            const uint32_t a = rom.word(off), b = rom.word(off + 4);
            if (plausible(a, b)) refs.push_back({ a, b, rom.word(off - 4) });
        }
        std::vector<std::pair<size_t, uint32_t>> constants;  // {posicion, valor}
        uint32_t hi[32] = {}; size_t hiAt[32] = {};
        const size_t codeLimit = (std::min)(rom.n, static_cast<size_t>(0x401000));
        for (size_t off = 0x1000; off + 4 <= codeLimit; off += 4)
        {
            const uint32_t w = rom.word(off), op = w >> 26, rs = (w >> 21) & 0x1Fu, rt = (w >> 16) & 0x1Fu;
            if (op == 0x0F) { hi[rt] = w << 16; hiAt[rt] = off; }
            else if (op == 0x09 && hiAt[rs] && off - hiAt[rs] <= 48)
            {
                const uint32_t value = hi[rs] + static_cast<uint32_t>(static_cast<int32_t>(static_cast<int16_t>(w & 0xFFFFu)));
                if (value >= 0x1000u && value <= rom.n && (value & 15u) == 0) constants.push_back({ off, value });
            }
        }
        for (size_t i = 0; i < constants.size(); ++i)
            for (size_t j = i > 5 ? i - 5 : 0; j < constants.size() && j < i + 6; ++j)
            {
                if (i == j) continue;
                const size_t distance = constants[i].first > constants[j].first ? constants[i].first - constants[j].first : constants[j].first - constants[i].first;
                if (distance <= 48 && plausible(constants[i].second, constants[j].second)) refs.push_back({ constants[i].second, constants[j].second, 0 });
            }
        return refs;
    }

    // Tablas de segmentos del juego: cuatro palabras seguidas {inicio, fin} en RAM y {inicio, fin} en ROM, en
    // cualquiera de los dos ordenes (el fin en RAM puede incluir la BSS). Dan la direccion de modulos pequenos que se
    // turnan en la misma zona y que solos no reunen votos (Knife Edge: intro, menus y fases)
    struct Segment { uint32_t rom, size, vram, textSize, votes; };
    std::vector<Segment> findTableSegments(const Bytes& rom)
    {
        std::map<uint32_t, Segment> best;  // por posicion en ROM: la direccion que mejor cuadra con sus llamadas
        std::set<std::array<uint32_t, 3>> seen;
        auto consider = [&](uint32_t ram, uint32_t ramEnd, uint32_t from, uint32_t to) {
            if (ram < 0x80000400u || ramEnd > 0x80800000u || ramEnd <= ram || (ram & 7u)) return;
            if (from < 0x1000u || (from & 15u) || to <= from || to > rom.n) return;
            const uint32_t size = to - from;
            if (size < 0x200u || size > 0x400000u || ramEnd - ram < size) return;
            if (!seen.insert({ from, size, ram }).second) return;
            const Bytes block{ rom.d + from, size };
            const std::vector<Cluster> code = findCodeClusters(block, 0, 3);
            if (code.empty()) return;
            const uint32_t textSize = static_cast<uint32_t>(code.back().textEnd) & ~3u;
            // Las llamadas del modulo a si mismo deben caer en comienzos de funcion
            std::set<uint32_t> targets;
            for (uint32_t off = 0; off + 4 <= textSize; off += 4)
            {
                const uint32_t w = block.word(off);
                if ((w >> 26) != 3u) continue;
                const uint32_t at = jumpTarget(ram, w) - ram;
                if (at < textSize) targets.insert(at);
            }
            uint32_t hits = 0;
            for (uint32_t at : targets)
            {
                uint32_t back = at;
                while (back >= 8 && block.word(back - 4) == 0 && block.word(back - 8) != kJrRaWord) back -= 4;
                if (isPrologue(block.word(at)) || back == 0 || (back >= 8 && block.word(back - 8) == kJrRaWord)) ++hits;
            }
            const uint32_t misses = static_cast<uint32_t>(targets.size()) - hits;
            if (hits < 2 || hits < 4 * misses) return;
            const auto it = best.find(from);
            if (it == best.end() || hits > it->second.votes) best[from] = { from, size, ram, textSize, hits };
        };
        for (size_t off = 0x1000; off + 16 <= rom.n; off += 4)
        {
            const uint32_t a = rom.word(off), b = rom.word(off + 4), c = rom.word(off + 8), d = rom.word(off + 12);
            consider(a, b, c, d);
            consider(c, d, a, b);
        }
        std::vector<Segment> result;
        for (const auto& s : best) result.push_back(s.second);
        return result;
    }

    // loadAddress: donde IPL3 deja ROM 0x1000; cic 0 = desconocido (se deduce de los votos)
    std::vector<CodeSection> detectCodeSections(const Bytes& rom, uint32_t loadAddress, int cic)
    {
        std::vector<CodeSection> sections;
        if (rom.n <= 0x2000) return sections;
        const std::vector<Cluster> clusters = findCodeClusters(rom);
        const std::vector<LoadRef> refs = findLoadReferences(rom);

        // Segmento principal: lo que IPL3 copia desde ROM 0x1000
        CodeSection primary;
        primary.rom = 0x1000;
        primary.vram = loadAddress;
        size_t mainEnd = 0x1000;
        size_t next = 0;
        // Acclaim (Armorines, Turok 2 y 3, South Park...): el codigo que IPL3 copia esta enlazado en 0x00200000 + RAM y el
        // arranque lo mapea con la TLB sobre la RAM. Sus `jal` apuntan 2 MiB por encima de donde queda: la seccion se presenta
        // en 0x80200400 y el runtime traduce las direcciones virtuales 0x002xxxxx a esa clave (func_table.c: n64_vram_shift).
        // Solo con CIC conocido y muchos destinos coincidentes en el primer MiB; el primer grupo (libultra) puede no reunir votos
        bool tlbLinked = false;
        if (cic != 0)
        {
            uint32_t linked = 0, linked1 = 0, direct = 0;
            for (const Cluster& c : clusters)
            {
                if (c.start >= 0x101000) break;
                const Vote v = voteBase(rom, c.start, c.textEnd);
                if (!confident(v)) continue;
                const uint32_t base = v.base - static_cast<uint32_t>(c.start - 0x1000);
                if (base == loadAddress + 0x200000u) linked += v.votes;
                else if (base == loadAddress + 0x100000u) linked1 += v.votes;  // Re-Volt, Shadow Man...: 1 MiB por encima
                else if (base == loadAddress) direct += v.votes;
            }
            if ((linked >= 100 || linked1 >= 40) && direct == 0)
            {
                tlbLinked = true;
                primary.vram = loadAddress + (linked >= linked1 ? 0x200000u : 0x100000u);
                primary.votes = (std::max)(linked, linked1);
                primary.secondVotes = 0;
            }
        }
        // Delante del codigo puede haber datos (Fighting Force 64: empieza 87 KB dentro) o un grupo sin votos: con CIC
        // conocido basta un grupo del MiB que copia IPL3 que vote con claridad la direccion en la que IPL3 lo deja
        bool late = false;
        for (size_t i = 0; cic != 0 && !tlbLinked && i < clusters.size() && clusters[i].start < 0x101000; ++i)
        {
            const Vote v = voteBase(rom, clusters[i].start, clusters[i].textEnd);
            if (!confident(v)) continue;
            // (codigo enlazado en otra direccion: lo decide lo de siempre)
            if (v.base - static_cast<uint32_t>(clusters[i].start - 0x1000) == loadAddress && v.votes >= 100 && (i > 0 || clusters[i].start >= 0x11000))
            { next = i; late = true; }
            break;
        }
        const size_t firstCluster = next;
        for (; next < clusters.size() && !tlbLinked; ++next)
        {
            const Cluster& c = clusters[next];
            const Vote v = voteBase(rom, c.start, c.textEnd);
            const uint32_t vramOfRom1000 = v.base - static_cast<uint32_t>(c.start - 0x1000);
            // El primer grupo fija la base; los siguientes se unen si concuerdan con ella
            // Con CIC conocido la base es la de IPL3; si no, se admiten sus desplazamientos (0, 1 o 2 MiB)
            const uint32_t shift = primary.vram - vramOfRom1000;
            const bool bootable = shift == 0 || (cic == 0 && (shift == 0x100000u || shift == 0x200000u));
            if (next == firstCluster && (c.start < 0x11000 || late) && confident(v) && bootable) { primary.vram = vramOfRom1000; primary.votes = v.votes; primary.secondVotes = v.second; }
            else if (!(primary.votes && confident(v) && vramOfRom1000 == primary.vram)) break;
            mainEnd = c.textEnd;
        }
        if (!primary.votes)
        {
            // Arranque minimo que carga el juego desde lejos (NFL Quarterback Club: el codigo esta al final del
            // cartucho y su direccion solo es multiplo de 4 respecto a su posicion). Se juntan los grupos seguidos
            // y se exige una votacion mucho mas clara; el principal queda en ese arranque, en su direccion de IPL3.
            // Solo si en el MiB que copia IPL3 apenas hay codigo: si lo hubiera, ese seria el principal
            size_t nearCode = 0;
            for (const Cluster& c : clusters)
                if (c.start < 0x101000) nearCode += c.textEnd - c.start;
            for (size_t i = 0; i < clusters.size() && cic != 0 && nearCode < 0x8000;)
            {
                size_t last = i;
                while (last + 1 < clusters.size() && clusters[last + 1].start <= clusters[last].textEnd + 0x8000) ++last;
                const size_t start = clusters[i].start, end = clusters[last].textEnd;
                i = last + 1;
                if (start < 0x101000 || end - start < 0x10000 || end - start > 0x400000) continue;
                const Vote v = voteBase(rom, start, end, 4);
                if (v.votes < 200 || v.votes < 3 * v.second || v.base < 0x80000400u || v.base >= 0x80800000u) continue;
                CodeSection s;
                s.rom = static_cast<uint32_t>(start);
                s.size = static_cast<uint32_t>(end - start) & ~3u;
                s.vram = v.base;
                s.textEnd = s.vram + s.size;
                s.votes = v.votes; s.secondVotes = v.second;
                sections.push_back(s);
            }
            if (sections.empty()) return sections;
            size_t mainEnd2 = 0x1100;
            for (size_t off = 0x1000; off + 8 <= rom.n && off < mainEnd2 + 0x800 && off < 0x11000; off += 4)
                if (rom.word(off) == 0x03E00008u) mainEnd2 = off + 8;
            primary.vram = loadAddress;
            primary.votes = 1;
            primary.textEnd = primary.vram + static_cast<uint32_t>(mainEnd2 - 0x1000);
            primary.size = static_cast<uint32_t>(rom.n - 0x1000) & ~3u;
            sections.insert(sections.begin(), primary);
            return sections;
        }
        primary.textEnd = primary.vram + static_cast<uint32_t>(mainEnd - 0x1000);
        primary.size = static_cast<uint32_t>(rom.n - 0x1000) & ~3u;
        // El principal puede estar partido por datos: todo grupo posterior con la misma base es parte de el
        std::vector<bool> isPrimary(clusters.size(), false);
        for (size_t i = next; i < clusters.size(); ++i)
        {
            const Cluster& c = clusters[i];
            const Vote v = voteBase(rom, c.start, c.textEnd);
            if (!confident(v) || v.base - static_cast<uint32_t>(c.start - 0x1000) != primary.vram) continue;
            isPrimary[i] = true;
            primary.textEnd = primary.vram + static_cast<uint32_t>(c.textEnd - 0x1000);
        }
        // Enlazado 1 MiB por encima (Re-Volt, Shadow Man): tras el ultimo grupo reconocido sigue codigo (funciones hoja
        // alcanzadas solo por `jal`, comparaciones de 64 bits) hasta que pasa 4 KiB sin un solo `jr ra`
        if (tlbLinked && primary.vram == loadAddress + 0x100000u)
        {
            size_t end = primary.textEnd - primary.vram + 0x1000;
            for (size_t off = end; off + 4 <= rom.n && off < end + 0x1000; off += 4)
                if (rom.word(off) == 0x03E00008u) { end = off + 8; off = end; }
            primary.textEnd = primary.vram + static_cast<uint32_t>(end - 0x1000);
        }
        sections.push_back(primary);

        // Con codigo paginado hay modulos pequenos que el arranque copia a otra zona y ejecuta alli (el
        // descompresor de GoldenEye): reunen pocos votos, pero empiezan en una direccion redonda
        bool paged = false;
        for (size_t i = next; i < clusters.size() && !paged; ++i)
        {
            const Vote v = voteBase(rom, clusters[i].start, clusters[i].textEnd);
            paged = confident(v) && v.votes >= 100 && v.base >= 0x7EFF0000u && v.base < kPagedEnd;
        }

        uint32_t sharedCount = 0;  // secciones sin comprimir que comparten direccion con otra
        for (size_t i = next; i < clusters.size(); ++i)
        {
            const Cluster& c = clusters[i];
            const Vote v = voteBase(rom, c.start, c.textEnd);
            const uint32_t moduleStart = v.base + static_cast<uint32_t>(c.firstPrologue - c.start);
            const bool module = paged && v.votes >= 4 && v.votes >= 3 * v.second && (moduleStart & 0xFFFFu) == 0 &&
                                moduleStart >= 0x80000000u && moduleStart < 0x80800000u;
            if (isPrimary[i] || !(confident(v) || module)) continue;

            // Referencia de carga que envuelve el codigo: la que empieza mas tarde y acaba antes. Si ademas la
            // palabra anterior es la direccion deducida (comando de carga a direccion fija), tiene prioridad.
            const LoadRef* best = nullptr;
            bool bestHasVram = false;
            for (const LoadRef& r : refs)
            {
                if (r.start > c.firstPrologue || r.start + 0x4000u < c.start || r.end < c.textEnd) continue;
                const bool hasVram = r.precedingWord == v.base + static_cast<uint32_t>(static_cast<int64_t>(r.start) - static_cast<int64_t>(c.start));
                if (!best || (hasVram && !bestHasVram) ||
                    (hasVram == bestHasVram && (r.start > best->start || (r.start == best->start && r.end < best->end))))
                { best = &r; bestHasVram = hasVram; }
            }

            CodeSection s;
            if (best) { s.rom = best->start; s.size = best->end - best->start; s.fromLoadReference = true; }
            else
            {
                s.rom = static_cast<uint32_t>(c.firstPrologue & ~static_cast<size_t>(15));
                size_t limit = (std::min)(c.textEnd + 0x20000, rom.n);
                if (i + 1 < clusters.size()) limit = (std::min)(limit, clusters[i + 1].start);
                s.size = static_cast<uint32_t>((std::max)(limit, c.textEnd) - s.rom) & ~3u;
            }
            s.vram = v.base + static_cast<uint32_t>(static_cast<int64_t>(s.rom) - static_cast<int64_t>(c.start));
            s.textEnd = s.vram + static_cast<uint32_t>(c.textEnd - s.rom);
            s.votes = v.votes; s.secondVotes = v.second;
            if (s.vram >= 0x7EFF0000u && s.vram < kPagedBase)  // datos delante de la zona paginada: fuera
            {
                const uint32_t extra = kPagedBase - s.vram;
                if (extra >= s.size) continue;
                s.rom += extra; s.size -= extra; s.vram = kPagedBase;
            }
            if ((s.vram & 3u) || !isCodeRange(s.vram, static_cast<uint64_t>(s.vram) + 4u)) continue;

            // Overlays que se turnan en la misma zona: sus funciones llevan sufijo y el runtime elige segun lo que
            // haya en RDRAM. Lo que pisaria el codigo principal no se recompila
            bool clashes = false;
            for (const CodeSection& o : sections)
            {
                const bool primaryCode = &o == &sections.front();
                const uint32_t oEnd = primaryCode ? o.textEnd : o.vram + o.size;
                if (!o.recompile || s.vram >= oEnd || o.vram >= s.vram + s.size) continue;
                if (primaryCode) s.recompile = false;
                else clashes = true;
            }
            if (clashes && s.recompile) s.block = ++sharedCount;
            sections.push_back(s);
        }
        // Modulos de las tablas de segmentos que los votos no hayan recogido ya
        for (const Segment& t : findTableSegments(rom))
        {
            if (tlbLinked) break;
            const uint64_t mainCode = 0x1000u + static_cast<uint64_t>(sections.front().textEnd - sections.front().vram);
            bool taken = t.rom < mainCode;
            for (size_t i = 1; i < sections.size() && !taken; ++i)
                taken = t.rom < sections[i].rom + sections[i].size && sections[i].rom < t.rom + t.size;
            if (taken) continue;
            CodeSection s;
            s.rom = t.rom; s.size = t.size & ~3u; s.vram = t.vram; s.textEnd = t.vram + t.textSize;
            s.votes = t.votes; s.fromLoadReference = true;
            bool clashes = false;
            for (const CodeSection& o : sections)
            {
                const bool primaryCode = &o == &sections.front();
                const uint32_t oEnd = primaryCode ? o.textEnd : o.vram + o.size;
                if (!o.recompile || s.vram >= oEnd || o.vram >= s.vram + s.size) continue;
                if (primaryCode) s.recompile = false;
                else clashes = true;
            }
            if (!s.recompile) continue;
            if (clashes) s.block = ++sharedCount;
            sections.push_back(s);
        }
        return sections;
    }

    // ---- Descompresores ----
    // DEFLATE (RFC 1951) sin cabeceras: lo que Rare guarda tras la marca 0x1172 de sus bloques RZIP
    class Inflater
    {
    public:
        // `exact` false: se desconoce el tamano y `expected` es solo el maximo admitido
        Inflater(const uint8_t* data, size_t size, std::vector<uint8_t>& out, size_t expected, bool exact = true)
            : in_(data), n_(size), out_(out), expected_(expected), exact_(exact) {}

        // Bytes de entrada leidos (el ultimo puede estar a medias)
        size_t consumed() const { return pos_; }

        bool run()
        {
            for (bool last = false; !last;)
            {
                last = bits(1) != 0;
                const uint32_t type = bits(2);
                bool ok = false;
                if (type == 0) ok = stored();
                else if (type == 1) ok = fixedBlock();
                else if (type == 2) ok = dynamicBlock();
                if (!ok || failed_) return false;
            }
            return !exact_ || out_.size() == expected_;
        }

    private:
        struct Huffman { uint16_t count[16]; uint16_t symbol[288]; };

        uint32_t bits(int need)
        {
            while (held_ < need)
            {
                if (pos_ >= n_) { failed_ = true; return 0; }
                buffer_ |= static_cast<uint32_t>(in_[pos_++]) << held_;
                held_ += 8;
            }
            const uint32_t value = buffer_ & ((1u << need) - 1u);
            buffer_ >>= need;
            held_ -= need;
            return value;
        }

        // false si las longitudes describen mas codigos de los que caben
        static bool build(Huffman& h, const uint8_t* lengths, int symbols)
        {
            std::memset(h.count, 0, sizeof(h.count));
            for (int i = 0; i < symbols; ++i) ++h.count[lengths[i]];
            int left = 1;
            for (int len = 1; len < 16; ++len) { left = (left << 1) - h.count[len]; if (left < 0) return false; }
            uint16_t next[16] = {};
            for (int len = 1; len < 15; ++len) next[len + 1] = static_cast<uint16_t>(next[len] + h.count[len]);
            for (int i = 0; i < symbols; ++i) if (lengths[i]) h.symbol[next[lengths[i]]++] = static_cast<uint16_t>(i);
            return true;
        }

        int decode(const Huffman& h)
        {
            int code = 0, first = 0, index = 0;
            for (int len = 1; len < 16; ++len)
            {
                code |= static_cast<int>(bits(1));
                const int count = h.count[len];
                if (code - first < count) return h.symbol[index + code - first];
                index += count;
                first = (first + count) << 1;
                code <<= 1;
                if (failed_) break;
            }
            return -1;
        }

        bool stored()
        {
            buffer_ = 0; held_ = 0;
            if (pos_ + 4 > n_) return false;
            const size_t length = in_[pos_] | (static_cast<size_t>(in_[pos_ + 1]) << 8);
            if ((length ^ 0xFFFFu) != (in_[pos_ + 2] | (static_cast<size_t>(in_[pos_ + 3]) << 8))) return false;
            pos_ += 4;
            if (pos_ + length > n_ || out_.size() + length > expected_) return false;
            out_.insert(out_.end(), in_ + pos_, in_ + pos_ + length);
            pos_ += length;
            return true;
        }

        bool codes(const Huffman& literals, const Huffman& distances)
        {
            static const uint16_t lengthBase[29] = { 3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258 };
            static const uint8_t lengthExtra[29] = { 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0 };
            static const uint16_t distanceBase[30] = { 1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577 };
            static const uint8_t distanceExtra[30] = { 0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13 };
            for (;;)
            {
                int symbol = decode(literals);
                if (symbol < 0 || failed_) return false;
                if (symbol == 256) return true;
                if (symbol < 256)
                {
                    if (out_.size() >= expected_) return false;
                    out_.push_back(static_cast<uint8_t>(symbol));
                    continue;
                }
                symbol -= 257;
                if (symbol >= 29) return false;
                const size_t length = lengthBase[symbol] + bits(lengthExtra[symbol]);
                const int code = decode(distances);
                if (code < 0 || code >= 30) return false;
                const size_t back = distanceBase[code] + bits(distanceExtra[code]);
                if (back > out_.size() || out_.size() + length > expected_) return false;
                for (size_t k = 0; k < length; ++k) out_.push_back(out_[out_.size() - back]);
            }
        }

        bool fixedBlock()
        {
            uint8_t lengths[288];
            for (int i = 0; i < 288; ++i) lengths[i] = i < 144 ? 8 : i < 256 ? 9 : i < 280 ? 7 : 8;
            Huffman literals, distances;
            if (!build(literals, lengths, 288)) return false;
            std::memset(lengths, 5, 30);
            return build(distances, lengths, 30) && codes(literals, distances);
        }

        bool dynamicBlock()
        {
            static const uint8_t order[19] = { 16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15 };
            const int literalCount = static_cast<int>(bits(5)) + 257, distanceCount = static_cast<int>(bits(5)) + 1;
            const int lengthCount = static_cast<int>(bits(4)) + 4;
            if (literalCount > 286 || distanceCount > 30) return false;
            uint8_t lengths[320] = {};
            for (int i = 0; i < lengthCount; ++i) lengths[order[i]] = static_cast<uint8_t>(bits(3));
            Huffman meta, literals, distances;
            if (!build(meta, lengths, 19)) return false;
            const int total = literalCount + distanceCount;
            for (int i = 0; i < total;)
            {
                const int symbol = decode(meta);
                if (symbol < 0 || failed_) return false;
                if (symbol < 16) { lengths[i++] = static_cast<uint8_t>(symbol); continue; }
                uint8_t value = 0;
                int repeat = 0;
                if (symbol == 16) { if (!i) return false; value = lengths[i - 1]; repeat = 3 + static_cast<int>(bits(2)); }
                else if (symbol == 17) repeat = 3 + static_cast<int>(bits(3));
                else repeat = 11 + static_cast<int>(bits(7));
                if (i + repeat > total) return false;
                while (repeat--) lengths[i++] = value;
            }
            return build(literals, lengths, literalCount) && build(distances, lengths + literalCount, distanceCount) &&
                   codes(literals, distances);
        }

        const uint8_t* in_;
        size_t n_, pos_ = 0;
        uint32_t buffer_ = 0;
        int held_ = 0;
        bool failed_ = false;
        std::vector<uint8_t>& out_;
        size_t expected_;
        bool exact_;
    };

    // ---- RNC ProPack (Turok y otros): "RNC", metodo, tamanos, CRC-16 de ambos lados y los datos ----
    uint16_t rncCrc(const uint8_t* data, size_t size)
    {
        static const auto table = [] {
            std::array<uint16_t, 256> t{};
            for (uint32_t i = 0; i < 256; ++i)
            {
                uint32_t c = i;
                for (int k = 0; k < 8; ++k) c = (c & 1u) ? (c >> 1) ^ 0xA001u : c >> 1;
                t[i] = static_cast<uint16_t>(c);
            }
            return t;
        }();
        uint16_t crc = 0;
        for (size_t i = 0; i < size; ++i) crc = static_cast<uint16_t>(table[(crc ^ data[i]) & 0xFFu] ^ (crc >> 8));
        return crc;
    }

    // Metodo 1: tres tablas Huffman por tramo; los bits van en palabras de 16 y los literales, intercalados
    class Rnc1
    {
    public:
        Rnc1(const uint8_t* data, size_t size, std::vector<uint8_t>& out, size_t expected)
            : in_(data), n_(size), out_(out), expected_(expected) {}

        bool run()
        {
            buffer_ = word(0);
            held_ = 16;
            take(2);
            while (out_.size() < expected_ && !failed_)
            {
                Table raw, distance, length;
                read(raw); read(distance); read(length);
                for (uint32_t chunks = take(16); !failed_;)
                {
                    const uint32_t literals = value(raw);
                    if (literals)
                    {
                        if (pos_ + literals > n_ || out_.size() + literals > expected_) return false;
                        out_.insert(out_.end(), in_ + pos_, in_ + pos_ + literals);
                        pos_ += literals;
                        // Los 16 bits adelantados eran en realidad literales: se vuelven a leer tras ellos
                        held_ -= 16;
                        buffer_ &= (1u << held_) - 1u;
                        buffer_ |= static_cast<uint64_t>(word(pos_)) << held_;
                        held_ += 16;
                    }
                    if (chunks <= 1) break;
                    --chunks;
                    const size_t back = static_cast<size_t>(value(distance)) + 1u, count = static_cast<size_t>(value(length)) + 2u;
                    if (failed_ || back > out_.size() || out_.size() + count > expected_) return false;
                    for (size_t k = 0; k < count; ++k) out_.push_back(out_[out_.size() - back]);
                }
            }
            return !failed_ && out_.size() == expected_;
        }

    private:
        struct Entry { uint32_t code, bits, symbol; };
        struct Table { Entry entries[32]; uint32_t count = 0; };

        uint32_t word(size_t at) const { return (at < n_ ? in_[at] : 0u) | ((at + 1 < n_ ? static_cast<uint32_t>(in_[at + 1]) : 0u) << 8); }
        uint32_t take(uint32_t bits)
        {
            const uint32_t result = static_cast<uint32_t>(buffer_) & ((1u << bits) - 1u);
            buffer_ >>= bits;
            held_ -= bits;
            if (held_ < 16)
            {
                pos_ += 2;
                if (pos_ > n_ + 4) failed_ = true;
                buffer_ |= static_cast<uint64_t>(word(pos_)) << held_;
                held_ += 16;
            }
            return result;
        }
        void read(Table& t)
        {
            const uint32_t symbols = take(5);
            uint32_t lengths[32] = {}, longest = 0;
            for (uint32_t i = 0; i < symbols; ++i) { lengths[i] = take(4); longest = (std::max)(longest, lengths[i]); }
            uint32_t code = 0;
            for (uint32_t bits = 1; bits <= longest; ++bits)
            {
                for (uint32_t s = 0; s < symbols; ++s)
                {
                    if (lengths[s] != bits || t.count >= 32) continue;
                    uint32_t mirrored = 0;
                    for (uint32_t k = 0; k < bits; ++k) mirrored |= ((code >> k) & 1u) << (bits - 1 - k);
                    t.entries[t.count++] = { mirrored, bits, s };
                    ++code;
                }
                code <<= 1;
            }
        }
        uint32_t value(const Table& t)
        {
            for (uint32_t i = 0; i < t.count; ++i)
            {
                const Entry& e = t.entries[i];
                if ((static_cast<uint32_t>(buffer_) & ((1u << e.bits) - 1u)) != e.code) continue;
                take(e.bits);
                if (e.symbol < 2) return e.symbol;
                if (e.symbol > 17) break;
                return (1u << (e.symbol - 1)) | take(e.symbol - 1);
            }
            failed_ = true;
            return 0;
        }

        const uint8_t* in_;
        size_t n_, pos_ = 0;
        uint64_t buffer_ = 0;
        uint32_t held_ = 0;
        bool failed_ = false;
        std::vector<uint8_t>& out_;
        size_t expected_;
    };

    // Metodo 2: codigos de longitud fija leidos bit a bit, en el mismo flujo que los literales
    bool rnc2(const uint8_t* in, size_t n, std::vector<uint8_t>& out, size_t expected)
    {
        size_t pos = 0;
        uint32_t held = 0, current = 0;
        bool failed = false;
        auto byte = [&]() -> uint32_t { if (pos >= n) { failed = true; return 0; } return in[pos++]; };
        auto bit = [&]() -> uint32_t { if (!held) { current = byte(); held = 8; } --held; return (current >> held) & 1u; };
        auto distance = [&]() -> uint32_t {
            uint32_t high = 0;
            if (bit())
            {
                high = bit();
                if (bit()) { high = ((high << 1) | bit()) | 4u; if (!bit()) high = (high << 1) | bit(); }
                else if (!high) high = bit() + 2u;
            }
            return ((high << 8) | byte()) + 1u;
        };
        bit(); bit();
        while (out.size() < expected && !failed)
        {
            if (!bit()) { out.push_back(static_cast<uint8_t>(byte())); continue; }
            uint32_t count = 0, back = 0;
            if (bit())
            {
                if (bit())
                {
                    if (bit())
                    {
                        count = byte() + 8u;
                        if (count == 8u) { bit(); continue; }  // fin de tramo
                    }
                    else count = 3;
                    back = distance();
                }
                else { count = 2; back = byte() + 1u; }
            }
            else
            {
                count = bit() + 4u;
                if (bit()) count = ((count - 1u) << 1) + bit();
                if (count == 9u)  // serie de literales
                {
                    uint32_t run = 0;
                    for (int k = 0; k < 4; ++k) run = (run << 1) | bit();
                    for (run = (run << 2) + 12u; run && out.size() < expected; --run) out.push_back(static_cast<uint8_t>(byte()));
                    continue;
                }
                back = distance();
            }
            if (back > out.size()) return false;
            for (uint32_t k = 0; k < count && out.size() < expected; ++k) out.push_back(out[out.size() - back]);
        }
        return !failed && out.size() == expected;
    }

    bool isRnc(const Bytes& rom, size_t off)
    {
        return off + 18 <= rom.n && rom.d[off] == 'R' && rom.d[off + 1] == 'N' && rom.d[off + 2] == 'C' &&
               (rom.d[off + 3] == 1 || rom.d[off + 3] == 2 || rom.d[off + 3] == 0x81u);
    }

    bool decompressRnc(const Bytes& rom, size_t off, std::vector<uint8_t>& out)
    {
        const uint32_t size = rom.word(off + 4), packed = rom.word(off + 8);
        if (size < 64 || size > 0x400000u || !packed || packed > rom.n - off - 18) return false;
        const uint8_t* data = rom.d + off + 18;
        auto crcAt = [&](size_t at) { return static_cast<uint16_t>((rom.d[off + at] << 8) | rom.d[off + at + 1]); };
        // Metodo 0x81 de Acclaim: en +12 el numero de trozos de 4 KiB, detras de la cabecera sus tamanos comprimidos y
        // despues cada trozo como un flujo del metodo 1 (empieza en direccion par; del mismo tamano = sin comprimir)
        if (rom.d[off + 3] == 0x81u)
        {
            const uint32_t chunks = crcAt(12);
            if (chunks != (size + 4095u) / 4096u || off + 18 + 2ull * chunks > rom.n) return false;
            out.clear(); out.reserve(size);
            std::vector<uint8_t> chunk;
            size_t at = off + 18 + 2ull * chunks;
            for (uint32_t i = 0; i < chunks; ++i)
            {
                const size_t length = (static_cast<size_t>(data[2 * i]) << 8) | data[2 * i + 1];
                const size_t want = (std::min)(static_cast<size_t>(size) - out.size(), static_cast<size_t>(4096));
                if (!length || at + length > rom.n) return false;
                if (length == want) out.insert(out.end(), rom.d + at, rom.d + at + length);
                else
                {
                    chunk.clear();
                    if (!Rnc1(rom.d + at, length, chunk, want).run()) return false;
                    out.insert(out.end(), chunk.begin(), chunk.end());
                }
                at += (length + 1) & ~static_cast<size_t>(1);
            }
            return out.size() == size;
        }
        // La suma de los datos comprimidos no se exige: en los cartuchos de Acclaim muchos bloques no la cumplen (NFL
        // Quarterback Club: el programa entero) y la de lo descomprimido basta para saber que salio bien
        out.clear(); out.reserve(size);
        const bool ok = rom.d[off + 3] == 1 ? Rnc1(data, packed, out, size).run() : rnc2(data, packed, out, size);
        return ok && rncCrc(out.data(), out.size()) == crcAt(12);
    }

    bool isGzip(const Bytes& rom, size_t off);
    bool decompressGzip(const Bytes& rom, size_t off, std::vector<uint8_t>& out, size_t* next = nullptr);

    // Como en RZIP: el bloque gzip que sigue a uno de codigo y no es codigo son sus datos (tablas de saltos y de
    // punteros), que quedan contiguos en memoria
    void appendGzipData(const Bytes& rom, size_t off, std::vector<uint8_t>& code)
    {
        std::vector<uint8_t> first, data;
        size_t end = 0;
        if (!decompressGzip(rom, off, first, &end)) return;
        for (size_t at = end; at < end + 24 && at + 18 <= rom.n; ++at)
        {
            if (!isGzip(rom, at) || !decompressGzip(rom, at, data)) continue;
            size_t returns = 0;
            for (size_t p = 0; p + 4 <= data.size(); p += 4)
                returns += Bytes{ data.data(), data.size() }.word(p) == kJrRaWord;
            if (returns * 400u < data.size() / 4 || returns < 2) code.insert(code.end(), data.begin(), data.end());
            return;
        }
    }

    bool isGzip(const Bytes& rom, size_t off)
    {
        return off + 18 <= rom.n && rom.d[off] == 0x1F && rom.d[off + 1] == 0x8B && rom.d[off + 2] == 8 && !(rom.d[off + 3] & 0xE0u);
    }

    bool decompressGzip(const Bytes& rom, size_t off, std::vector<uint8_t>& out, size_t* next)
    {
        const uint8_t flags = rom.d[off + 3];
        size_t at = off + 10;
        if (flags & 4u) { if (at + 2 > rom.n) return false; at += 2 + (rom.d[at] | (static_cast<size_t>(rom.d[at + 1]) << 8)); }
        for (const uint8_t text : { 8u, 16u })  // nombre y comentario, terminados en cero
        {
            if (!(flags & text)) continue;
            while (at < rom.n && rom.d[at]) ++at;
            ++at;
        }
        if (flags & 2u) at += 2;
        if (at >= rom.n) return false;
        out.clear();
        Inflater inflater(rom.d + at, rom.n - at, out, 0x400000u, false);
        if (!inflater.run() || out.size() < 64) return false;
        if (next) *next = at + inflater.consumed() + 8;  // tras el flujo van el CRC y el tamano
        return true;
    }

    // Flujo zlib sin contenedor propio (Resident Evil 2: su programa y sus overlays): metodo DEFLATE, cabecera multiplo
    // de 31 y sin diccionario. Son solo dos bytes, asi que se exige ademas el Adler-32 del final
    bool isZlib(const Bytes& rom, size_t off)
    {
        return off + 18 <= rom.n && (rom.d[off] & 0x8Fu) == 0x08u && !(rom.d[off + 1] & 0x20u) &&
               ((static_cast<uint32_t>(rom.d[off]) << 8) | rom.d[off + 1]) % 31u == 0;
    }

    bool decompressZlib(const Bytes& rom, size_t off, std::vector<uint8_t>& out, size_t* next = nullptr)
    {
        out.clear();
        Inflater inflater(rom.d + off + 2, rom.n - off - 2, out, 0x400000u, false);
        if (!inflater.run() || out.size() < 64) return false;
        const size_t at = off + 2 + inflater.consumed();
        if (at + 4 > rom.n) return false;
        uint32_t a = 1, b = 0;
        for (size_t i = 0; i < out.size();)
        {
            for (const size_t stop = (std::min)(out.size(), i + 5000); i < stop; ++i) { a += out[i]; b += a; }
            a %= 65521u; b %= 65521u;
        }
        if (rom.word(at) != ((b << 16) | a)) return false;
        if (next) *next = at + 4;
        return true;
    }

    // RefPack de Electronic Arts (WCW Backstage Assault: su programa y sus overlays): 0x10FB, tamano en 3 bytes y
    // ordenes de literales y copias. Con 0x11FB va delante el tamano comprimido. Solo se admite si la ultima orden
    // (0xFC..0xFF) deja exactamente el tamano anunciado
    bool isRefPack(const Bytes& rom, size_t off)
    {
        return off + 18 <= rom.n && (rom.d[off] & 0xFEu) == 0x10u && rom.d[off + 1] == 0xFBu;
    }

    bool decompressRefPack(const Bytes& rom, size_t off, std::vector<uint8_t>& out, size_t* next = nullptr)
    {
        size_t at = off + ((rom.d[off] & 1u) ? 5 : 2);
        const size_t size = (static_cast<size_t>(rom.d[at]) << 16) | (static_cast<size_t>(rom.d[at + 1]) << 8) | rom.d[at + 2];
        at += 3;
        if (size < 64 || size > 0x400000u) return false;
        out.clear();
        for (bool last = false; !last;)
        {
            if (at >= rom.n) return false;
            const uint32_t first = rom.d[at++];
            const size_t extra = first < 0x80u ? 1 : first < 0xC0u ? 2 : first < 0xE0u ? 3 : 0;
            if (at + extra > rom.n) return false;
            const uint8_t* b = rom.d + at;
            at += extra;
            size_t literals = first & 3u, count = 0, back = 0;
            if (first < 0x80u)
            {
                count = ((first >> 2) & 7u) + 3u;
                back = ((first & 0x60u) << 3) + b[0] + 1u;
            }
            else if (first < 0xC0u)
            {
                literals = b[0] >> 6;
                count = (first & 0x3Fu) + 4u;
                back = ((b[0] & 0x3Fu) << 8) + b[1] + 1u;
            }
            else if (first < 0xE0u)
            {
                count = ((first & 0x0Cu) << 6) + b[2] + 5u;
                back = ((first & 0x10u) << 12) + (static_cast<size_t>(b[0]) << 8) + b[1] + 1u;
            }
            else if (first < 0xFCu) literals = ((first & 0x1Fu) << 2) + 4u;
            else last = true;
            if (at + literals > rom.n || out.size() + literals + count > size) return false;
            out.insert(out.end(), rom.d + at, rom.d + at + literals);
            at += literals;
            if (count && back > out.size()) return false;
            for (size_t k = 0; k < count; ++k) out.push_back(out[out.size() - back]);
        }
        if (out.size() != size) return false;
        if (next) *next = at;
        return true;
    }

    // Perfect Dark: 0x1173, tamano en 3 bytes y DEFLATE. Su codigo paginado son bloques seguidos de 4 KiB (una
    // pagina cada uno): se devuelven unidos. `next`: primer byte de la ROM posterior a lo leido
    bool decompressPaged(const Bytes& rom, size_t off, std::vector<uint8_t>& out, size_t* next = nullptr)
    {
        out.clear();
        std::vector<uint8_t> page;
        for (size_t at = off;;)
        {
            if (at + 6 > rom.n) break;
            const size_t size = (static_cast<size_t>(rom.d[at + 2]) << 16) | (static_cast<size_t>(rom.d[at + 3]) << 8) | rom.d[at + 4];
            if (size < 64 || size > 0x400000u || (rom.d[at + 5] & 6u) == 6u) break;
            page.clear();
            Inflater inflater(rom.d + at + 5, rom.n - at - 5, page, size);
            if (!inflater.run() || out.size() + page.size() > 0x400000u) break;
            out.insert(out.end(), page.begin(), page.end());
            const size_t end = at + 5 + inflater.consumed();
            if (next) *next = end;
            if (size != 4096) break;
            size_t following = end;
            while (following < end + 16 && following + 6 <= rom.n && !(rom.d[following] == 0x11 && rom.d[following + 1] == 0x73)) ++following;
            if (following >= end + 16) break;
            at = following;
        }
        return !out.empty();
    }

    // `next`: posicion en la ROM del primer byte posterior al bloque
    bool decompressRzip(const Bytes& rom, size_t off, std::vector<uint8_t>& out, size_t* next = nullptr)
    {
        if (off + 8 > rom.n) return false;
        const uint32_t size = rom.word(off + 2);
        // Los tres primeros bits del flujo: el tipo de bloque 3 no existe
        if (size < 64 || size > 0x400000u || (rom.d[off + 6] & 6u) == 6u) return false;
        out.clear(); out.reserve(size);
        Inflater inflater(rom.d + off + 6, rom.n - off - 6, out, size);
        if (!inflater.run()) return false;
        if (next) *next = off + 6 + inflater.consumed();
        return true;
    }

    // Rare guarda cada modulo como dos bloques seguidos, codigo y datos, que quedan contiguos en RAM: las
    // tablas de saltos y de punteros estan en el segundo. Se anaden a `code` si el bloque siguiente no es codigo
    void appendRzipData(const Bytes& rom, size_t off, std::vector<uint8_t>& code)
    {
        std::vector<uint8_t> first, data;
        size_t end = 0;
        if (!decompressRzip(rom, off, first, &end)) return;
        for (size_t at = end; at < end + 16 && at + 8 <= rom.n; ++at)
        {
            if (rom.d[at] != 0x11 || rom.d[at + 1] != 0x72 || !decompressRzip(rom, at, data)) continue;
            size_t returns = 0;
            for (size_t p = 0; p + 4 <= data.size(); p += 4)
                returns += Bytes{ data.data(), data.size() }.word(p) == kJrRaWord;
            if (returns * 400u < data.size() / 4 || returns < 2) code.insert(code.end(), data.begin(), data.end());
            return;
        }
    }

    bool decompressBlock(const Bytes& rom, size_t off, std::vector<uint8_t>& out)
    {
        if (rom.d[off] == 0x11 && rom.d[off + 1] == 0x72) return decompressRzip(rom, off, out);
        if (rom.d[off] == 0x11 && rom.d[off + 1] == 0x73) return decompressPaged(rom, off, out);
        if (isGzip(rom, off)) return decompressGzip(rom, off, out);
        if (isRnc(rom, off)) return decompressRnc(rom, off, out);
        if (isZlib(rom, off)) return decompressZlib(rom, off, out);
        if (isRefPack(rom, off)) return decompressRefPack(rom, off, out);
        const uint32_t size = rom.word(off + 4);
        if (size < 64 || size > 0x400000u) return false;
        out.clear(); out.reserve(size);
        const char kind = static_cast<char>(rom.d[off + 2]);  // 'O' = MIO0, 'y' = Yay0, 'z' = Yaz0
        auto copyBack = [&](uint32_t count, uint32_t back) {
            if (back > out.size()) return false;
            for (uint32_t k = 0; k < count; ++k) out.push_back(out[out.size() - back]);
            return true;
        };
        if (kind == 'z')
        {
            size_t p = off + 16; uint32_t bits = 0, left = 0;
            while (out.size() < size)
            {
                if (!left) { if (p >= rom.n) return false; bits = rom.d[p++]; left = 8; }
                if (bits & 0x80u) { if (p >= rom.n) return false; out.push_back(rom.d[p++]); }
                else
                {
                    if (p + 2 > rom.n) return false;
                    const uint32_t b1 = rom.d[p], b2 = rom.d[p + 1]; p += 2;
                    uint32_t count = b1 >> 4;
                    if (count) count += 2; else { if (p >= rom.n) return false; count = rom.d[p++] + 0x12u; }
                    if (!copyBack(count, (((b1 & 0xFu) << 8) | b2) + 1u)) return false;
                }
                bits <<= 1; --left;
            }
        }
        else
        {
            const uint32_t linkOff = rom.word(off + 8), dataOff = rom.word(off + 12);
            if (linkOff < 16 || dataOff < 16 || off + dataOff >= rom.n || off + linkOff >= rom.n) return false;
            size_t link = off + linkOff, data = off + dataOff;
            for (size_t bit = 0; out.size() < size; ++bit)
            {
                if (off + 16 + (bit >> 3) >= rom.n) return false;
                if (rom.d[off + 16 + (bit >> 3)] & (0x80u >> (bit & 7u))) { if (data >= rom.n) return false; out.push_back(rom.d[data++]); continue; }
                if (link + 2 > rom.n) return false;
                const uint32_t v = (static_cast<uint32_t>(rom.d[link]) << 8) | rom.d[link + 1]; link += 2;
                uint32_t count = v >> 12;
                if (kind == 'O') count += 3;
                else if (count) count += 2;
                else { if (data >= rom.n) return false; count = rom.d[data++] + 18u; }
                if (!copyBack(count, (v & 0xFFFu) + 1u)) return false;
            }
        }
        out.resize(size);
        return true;
    }

    // ---- Overlays reubicables --------------------------------------------------------------
    // Zelda (OoT y MM): una tabla de archivos {inicio, fin, inicio en ROM, fin en ROM comprimido} y, al final de
    // cada overlay, el tamano de sus secciones y la lista de instrucciones que hay que reubicar al cargarlo. La
    // direccion con la que se enlazo figura en una tabla del juego: {inicio, fin, vramInicio, vramFin}
    struct RelocOverlay { CodeSection section; std::vector<uint8_t> bytes; };

    std::vector<RelocOverlay> findRelocatableOverlays(const Bytes& rom)
    {
        std::vector<RelocOverlay> overlays;
        size_t table = 0;
        for (size_t off = 0x1000; off + 32 <= rom.n && off < 0x40000; off += 16)
            if (rom.word(off) == 0 && rom.word(off + 4) == 0x1060 && rom.word(off + 8) == 0 && rom.word(off + 12) == 0 &&
                rom.word(off + 16) == 0x1060) { table = off; break; }
        if (!table) return overlays;

        std::map<std::pair<uint32_t, uint32_t>, std::vector<uint8_t>> files;  // {inicio, fin} -> contenido
        std::map<std::pair<uint32_t, uint32_t>, uint32_t> packedAt;
        for (size_t off = table; off + 16 <= rom.n; off += 16)
        {
            const uint32_t start = rom.word(off), end = rom.word(off + 4), at = rom.word(off + 8), packedEnd = rom.word(off + 12);
            if (!end) break;
            if (at == 0xFFFFFFFFu || end <= start || end - start > 0x400000u || at >= rom.n) continue;
            std::vector<uint8_t> bytes;
            if (!packedEnd) { if (at + static_cast<size_t>(end - start) > rom.n) continue; bytes.assign(rom.d + at, rom.d + at + (end - start)); }
            else if (at + 16 > rom.n || std::memcmp(rom.d + at, "Yaz0", 4) != 0 || !decompressBlock(rom, at, bytes)) continue;
            packedAt[{ start, end }] = at;
            files.emplace(std::make_pair(start, end), std::move(bytes));
        }

        std::map<std::pair<uint32_t, uint32_t>, uint32_t> linked;  // archivo -> direccion de enlace
        for (const auto& file : files)
        {
            const Bytes d{ file.second.data(), file.second.size() };
            for (size_t off = 0; off + 16 <= d.n; off += 4)
            {
                const uint32_t vram = d.word(off + 8), vramEnd = d.word(off + 12);
                if (vram < 0x80800000u || vram >= 0x81000000u || (vram & 15u) || vramEnd <= vram) continue;
                const auto key = std::make_pair(d.word(off), d.word(off + 4));
                if (key.second <= key.first || !files.count(key)) continue;
                const uint32_t length = key.second - key.first;
                if (vramEnd - vram >= length && vramEnd - vram < length + 0x40000u) linked.emplace(key, vram);
            }
        }

        for (const auto& entry : linked)
        {
            std::vector<uint8_t>& bytes = files[entry.first];
            const Bytes d{ bytes.data(), bytes.size() };
            if (d.n < 32 || (d.n & 3u)) continue;
            const uint32_t back = d.word(d.n - 4);
            if (back < 24 || back > d.n || (back & 3u)) continue;
            const size_t header = d.n - back;
            const uint64_t text = d.word(header), data = d.word(header + 4), rodata = d.word(header + 8), count = d.word(header + 16);
            if (!text || (text & 3u) || text + data + rodata > header || header + 20 + count * 4 + 4 > d.n) continue;
            const uint64_t bases[4] = { 0, 0, text, text + data };  // por identificador de seccion: 1, 2 y 3
            const uint32_t vram = entry.second, textEnd = vram + static_cast<uint32_t>(text);

            RelocOverlay o;
            o.section.vram = vram;
            o.section.textEnd = textEnd;
            o.section.size = static_cast<uint32_t>(d.n);
            o.section.packedRom = packedAt[entry.first];
            std::set<uint32_t> entries{ vram }, tableTargets;
            struct High { size_t index = 0; uint32_t word = 0; bool set = false; } high[32];
            bool valid = true;
            for (uint64_t i = 0; valid && i < count; ++i)
            {
                const uint32_t r = d.word(header + 20 + static_cast<size_t>(i) * 4);
                const uint32_t section = r >> 30, type = (r >> 24) & 0x3Fu;
                const uint64_t at = bases[section] + (r & 0x00FFFFFFu);
                if (!section || at + 4 > header) { valid = false; break; }
                const uint32_t word = d.word(static_cast<size_t>(at));
                const bool inText = section == 1;
                const uint32_t address = vram + static_cast<uint32_t>(at);
                if (type == 2u)
                {
                    // Un puntero a codigo desde .data es una funcion; desde .rodata, una entrada de tabla de saltos
                    if (word >= vram && word < textEnd) (section == 2 ? entries : tableTargets).insert(word);
                }
                else if (!inText) continue;
                else if (type == 4u)
                {
                    const uint32_t target = 0x80000000u | ((word & 0x03FFFFFFu) << 2);
                    if (target >= vram && target < textEnd) entries.insert(target);
                    o.section.relocs.push_back({ address, target, type });
                }
                else if (type == 5u)
                {
                    const uint32_t reg = (word >> 16) & 0x1Fu;
                    high[reg] = { o.section.relocs.size(), word, true };
                    o.section.relocs.push_back({ address, 0, type });
                }
                else if (type == 6u)
                {
                    const High& hi = high[(word >> 21) & 0x1Fu];
                    if (!hi.set) { valid = false; break; }
                    const uint32_t target = (hi.word << 16) + static_cast<uint32_t>(static_cast<int32_t>(static_cast<int16_t>(word & 0xFFFFu)));
                    if (!o.section.relocs[hi.index].target) o.section.relocs[hi.index].target = target;
                    if (target >= vram && target < textEnd && !(target & 3u)) entries.insert(target);
                    o.section.relocs.push_back({ address, target, type });
                }
                else valid = false;
            }
            if (!valid) continue;
            auto& relocs = o.section.relocs;
            relocs.erase(std::remove_if(relocs.begin(), relocs.end(), [](const SectionReloc& r) { return r.type == 5u && !r.target; }), relocs.end());
            std::sort(relocs.begin(), relocs.end(), [](const SectionReloc& x, const SectionReloc& y) { return x.vram < y.vram; });
            for (uint32_t t : tableTargets) entries.erase(t);
            o.section.entries.assign(entries.begin(), entries.end());
            o.section.tableTargets.assign(tableTargets.begin(), tableTargets.end());
            o.bytes = std::move(bytes);
            overlays.push_back(std::move(o));
        }
        return overlays;
    }

    // Motor de Paradigm (Indy Racing 2000, Beetle Adventure Racing, Duck Dodgers, F-1 World Grand Prix): cada modulo de
    // codigo es un IFF "FORM....MODU" con COMM {-, -, texto, rodata, datos, bss, reubicaciones}, CODE (texto + rodata +
    // datos) y RELA; los dos ultimos a veces van en un trozo "GZIP" {marca, tamano, MIO0}. No tiene direccion de
    // enlace: se le asigna una ficticia, se enlaza aqui y sigue como un overlay reubicable mas
    void findModuleOverlays(const Bytes& rom, std::vector<RelocOverlay>& overlays)
    {
        // Cada modulo empieza en un multiplo de 64 KB: todos sus pares HI16 / LO16 llevan el mismo acarreo
        uint32_t vram = 0x81000000u;
        std::set<std::pair<std::vector<uint8_t>, std::vector<uint8_t>>> seen;
        for (size_t at = 0x1000; at + 12 <= rom.n && vram < 0x8F000000u; at += 2)
        {
            if (std::memcmp(rom.d + at, "FORM", 4) != 0 || std::memcmp(rom.d + at + 8, "MODU", 4) != 0) continue;
            const size_t end = at + 8 + static_cast<size_t>(rom.word(at + 4));
            if (end > rom.n) continue;
            std::vector<uint8_t> comm, code, rela;
            uint32_t packed = 0;
            for (size_t p = at + 12; p + 8 <= end;)
            {
                const size_t length = rom.word(p + 4), body = p + 8;
                if (length > end - body) break;
                const uint8_t* tag = rom.d + p;
                std::vector<uint8_t> chunk;
                if (std::memcmp(tag, "GZIP", 4) == 0 && length > 24 && std::memcmp(rom.d + body + 8, "MIO0", 4) == 0)
                {
                    tag = rom.d + body;
                    if (!decompressBlock(rom, body + 8, chunk) || chunk.size() < rom.word(body + 4)) break;
                    if (std::memcmp(tag, "CODE", 4) == 0) packed = static_cast<uint32_t>(body + 8);
                }
                else chunk.assign(rom.d + body, rom.d + body + length);
                if (std::memcmp(tag, "COMM", 4) == 0) comm = std::move(chunk);
                else if (std::memcmp(tag, "CODE", 4) == 0) code = std::move(chunk);
                else if (std::memcmp(tag, "RELA", 4) == 0) rela = std::move(chunk);
                p = body + ((length + 1) & ~static_cast<size_t>(1));
            }
            if (comm.size() < 28 || code.empty()) continue;
            const Bytes c{ comm.data(), comm.size() };
            const uint64_t text = c.word(8), rodata = c.word(12), data = c.word(16), bss = c.word(20), count = c.word(24);
            const uint64_t length = text + rodata + data;
            if (!text || (text & 3u) || (length & 3u) || length > code.size() || bss > 0x100000u || count * 4 > rela.size()) continue;
            code.resize(static_cast<size_t>(length));
            if (!seen.emplace(code, rela).second) continue;

            const Bytes original{ code.data(), code.size() };
            std::vector<uint8_t> linked = code;
            auto patch = [&](size_t off, uint32_t value) {
                for (int k = 0; k < 4; ++k) linked[off + k] = static_cast<uint8_t>(value >> (24 - 8 * k));
            };
            // Secciones a las que apunta una reubicacion (texto, rodata, datos, bss) y en las que puede estar
            const uint64_t targets[4] = { 0, text, text + rodata, length };
            const uint64_t places[3] = { 0, text + rodata, text };  // texto, datos, rodata
            const uint32_t textEnd = vram + static_cast<uint32_t>(text);
            RelocOverlay o;
            std::set<uint32_t> entries{ vram }, tableTargets;
            size_t high = 0, highReloc = 0;
            bool hasHigh = false, highPending = false, highInText = false, valid = true;
            const Bytes r{ rela.data(), rela.size() };
            for (uint64_t i = 0; valid && i < count; ++i)
            {
                const uint32_t v = r.word(static_cast<size_t>(i) * 4);
                const uint32_t section = v >> 28, place = (v >> 26) & 3u, type = (v >> 22) & 15u;
                if (type == 3u || type == 4u) continue;
                if (section > 3u || place > 2u || (type > 2u && type != 5u && type != 6u)) { valid = false; break; }
                const uint64_t off = places[place] + (v & 0x3FFFFFu) * 2ull;
                if ((off & 3u) || off + 4 > length) { valid = false; break; }
                const uint32_t word = original.word(static_cast<size_t>(off));
                const uint32_t base = vram + static_cast<uint32_t>(targets[section]);
                const uint32_t address = vram + static_cast<uint32_t>(off);
                const bool inText = place == 0 && off < text;
                if (type == 0u)
                {
                    high = static_cast<size_t>(off); hasHigh = highPending = true; highInText = inText;
                    if (inText) { highReloc = o.section.relocs.size(); o.section.relocs.push_back({ address, 0, 5u }); }
                }
                else if (type == 1u)
                {
                    if (!hasHigh) { valid = false; break; }
                    const uint32_t target = base + (original.word(high) << 16) +
                        static_cast<uint32_t>(static_cast<int32_t>(static_cast<int16_t>(word & 0xFFFFu)));
                    patch(static_cast<size_t>(off), (word & 0xFFFF0000u) | (target & 0xFFFFu));
                    if (highPending)
                    {
                        patch(high, (original.word(high) & 0xFFFF0000u) | (((target + 0x8000u) >> 16) & 0xFFFFu));
                        if (highInText) o.section.relocs[highReloc].target = target;
                        highPending = false;
                    }
                    if (target >= vram && target < textEnd && !(target & 3u)) entries.insert(target);
                    if (inText) o.section.relocs.push_back({ address, target, 6u });
                }
                else if (type == 2u)
                {
                    const uint32_t target = base + ((word & 0x03FFFFFFu) << 2);
                    patch(static_cast<size_t>(off), (word & 0xFC000000u) | ((target >> 2) & 0x03FFFFFFu));
                    if (target >= vram && target < textEnd) entries.insert(target);
                    if (inText) o.section.relocs.push_back({ address, target, 4u });
                }
                else
                {
                    const uint32_t target = base + word;
                    patch(static_cast<size_t>(off), target);
                    if (target < vram || target >= textEnd || (target & 3u)) continue;
                    // Desde .rodata un puntero sin prologo es una entrada de tabla de saltos
                    const bool function = place != 2u || (original.word(target - vram) >> 16) == 0x27BDu;
                    (function ? entries : tableTargets).insert(target);
                }
            }
            if (!valid) continue;
            o.section.vram = vram;
            o.section.textEnd = textEnd;
            o.section.size = static_cast<uint32_t>(length);
            o.section.packedRom = packed;
            auto& relocs = o.section.relocs;
            relocs.erase(std::remove_if(relocs.begin(), relocs.end(), [](const SectionReloc& x) { return x.type == 5u && !x.target; }), relocs.end());
            std::sort(relocs.begin(), relocs.end(), [](const SectionReloc& x, const SectionReloc& y) { return x.vram < y.vram; });
            for (uint32_t t : tableTargets) entries.erase(t);
            o.section.entries.assign(entries.begin(), entries.end());
            o.section.tableTargets.assign(tableTargets.begin(), tableTargets.end());
            o.bytes = std::move(linked);
            overlays.push_back(std::move(o));
            vram += static_cast<uint32_t>((length + bss + 0xFFFFu) & ~static_cast<uint64_t>(0xFFFFu));
        }
    }

    // Modulos "USO" de Nintendo (1080 Snowboarding): el programa entero va en archivos reubicables que el juego carga
    // donde tiene sitio. Cada uno es una serie de trozos {tipo, tamano, 0, comprimido (Yay0), 0, datos}: 1 simbolos,
    // 2 / 3 / 4 reubicaciones de texto / datos / rodata, 5 texto, 6 datos, 7 rodata, 8 bss, 11 fin; empieza con un
    // trozo de tipo 0 y 0x2C bytes marcado con 0x12345678. Aqui se enlazan en una direccion ficticia para recompilarlos;
    // el juego corrige despues texto y datos, y el exportador lee esas correcciones de la memoria. Los simbolos de otro
    // modulo (clase 1) solo se conocen al cargar: su llamada apunta provisionalmente a la primera funcion del propio
    std::pair<size_t, size_t> findUsoModules(const Bytes& rom, std::vector<RelocOverlay>& overlays)
    {
        std::pair<size_t, size_t> region{ 0, 0 };
        uint32_t vram = 0x81000000u;
        for (const RelocOverlay& o : overlays) vram = (std::max)(vram, (o.section.vram + o.section.size + 0xFFFFu) & ~0xFFFFu);
        std::set<std::vector<uint8_t>> seen;  // modulos con el mismo codigo: basta uno, sirve para todos
        for (size_t at = 0x1000; at + 0x44 <= rom.n && vram < 0x8E000000u; at += 2)
        {
            if (rom.word(at) != 0 || rom.word(at + 4) != 0x2Cu || rom.word(at + 12) != 0x12345678u) continue;
            std::vector<uint8_t> chunk[8];
            uint32_t bss = 0;
            bool ended = false;
            size_t p = at + 12 + 0x2C;
            for (int i = 0; i < 16 && p + 12 <= rom.n; ++i)
            {
                const uint32_t type = rom.word(p), length = rom.word(p + 4);
                if (type == 11u) { ended = true; p += 12; break; }
                if (type > 12u || length > 0x800000u) break;
                if (type == 8u) { bss = length; p += 12; continue; }
                if (length > rom.n - p - 12) break;
                if (type >= 1u && type <= 7u)
                {
                    if (rom.d[p + 9] & 1u) { if (length < 16 || !decompressBlock(rom, p + 12, chunk[type])) break; }
                    else chunk[type].assign(rom.d + p + 12, rom.d + p + 12 + length);
                }
                p += 12 + length;
            }
            if (!ended) continue;
            if (!region.first) region.first = at;
            region.second = p;
            std::vector<uint8_t>& text = chunk[5];
            if (text.size() < 16 || (text.size() & 3u) || bss > 0x800000u || !seen.insert(text).second) continue;

            auto padded = [](size_t n) { return static_cast<uint32_t>((n + 15u) & ~static_cast<size_t>(15)); };
            uint32_t base[9] = {};
            base[5] = vram;
            base[7] = base[5] + padded(text.size());
            base[6] = base[7] + padded(chunk[7].size());
            base[8] = base[6] + padded(chunk[6].size());
            std::vector<uint8_t> image(base[8] - vram, 0);
            std::copy(text.begin(), text.end(), image.begin());
            std::copy(chunk[7].begin(), chunk[7].end(), image.begin() + (base[7] - vram));
            std::copy(chunk[6].begin(), chunk[6].end(), image.begin() + (base[6] - vram));
            const uint32_t textEnd = vram + static_cast<uint32_t>(text.size());
            auto inText = [&](uint32_t a) { return a >= vram && a < textEnd && !(a & 3u); };

            const Bytes syms{ chunk[1].data(), chunk[1].size() };
            const size_t symbols = syms.n / 12;
            std::set<uint32_t> entries, tableTargets;
            for (size_t i = 0; i < symbols; ++i)  // funciones exportadas
            {
                const uint32_t flags = syms.word(i * 12) >> 16;
                if ((flags & 7u) == 2u && (flags >> 4) == 5u && inText(vram + syms.word(i * 12 + 4))) entries.insert(vram + syms.word(i * 12 + 4));
            }
            const std::set<uint32_t> exported = entries;

            RelocOverlay o;
            o.section.uso = true;
            bool valid = true;
            auto word = [&](size_t off) { return Bytes{ image.data(), image.size() }.word(off); };
            auto put = [&](size_t off, uint32_t v) {
                for (int k = 0; k < 4; ++k) image[off + k] = static_cast<uint8_t>(v >> (24 - 8 * k));
            };
            std::vector<std::pair<size_t, bool>> externalCalls;  // posicion y si es `j`
            for (int table = 2; table <= 4 && valid; ++table)
            {
                const Bytes r{ chunk[table].data(), chunk[table].size() };
                const int target = table == 2 ? 5 : table == 3 ? 6 : 7;
                const size_t start = base[target] - vram, length = chunk[target].size();
                size_t highAt = SIZE_MAX;   // HI16 a la espera de su LO16
                uint32_t highImm = 0;
                for (size_t i = 0; i + 12 <= r.n && valid; i += 12)
                {
                    const uint32_t info = r.word(i), off = r.word(i + 4), type = info & 7u, index = info >> 4;
                    if (index >= symbols || type < 1u || type > 4u || (off & 1u) || static_cast<size_t>(off) + 4 > length) { valid = false; break; }
                    const uint32_t flags = syms.word(index * 12) >> 16, value = syms.word(index * 12 + 4);
                    const uint32_t kind = flags & 7u, section = flags >> 4;
                    const bool local = (kind == 2u || kind == 4u) && section >= 5u && section <= 8u;
                    const bool known = local || kind == 3u;
                    const uint32_t s = local ? base[section] + value : value;
                    const size_t pos = start + off;
                    const uint32_t w = word(pos), address = vram + static_cast<uint32_t>(pos);
                    const bool code = table == 2;
                    if (type == 1u)  // R_MIPS_26
                    {
                        const uint32_t destination = 0x80000000u | (((w & 0x03FFFFFFu) << 2) + s);
                        if (!known) { if (code) externalCalls.push_back({ pos, (w >> 26) == 2u }); }
                        else
                        {
                            put(pos, (w & 0xFC000000u) | ((destination >> 2) & 0x03FFFFFFu));
                            if (inText(destination) && (w >> 26) == 3u) entries.insert(destination);
                        }
                        if (code) o.section.relocs.push_back({ address, known ? destination : 0u, 4u });
                    }
                    else if (type == 3u)  // HI16
                    {
                        highAt = pos;
                        highImm = w & 0xFFFFu;
                        if (code) o.section.relocs.push_back({ address, known ? s : 0u, 5u });
                    }
                    else if (type == 2u)  // LO16
                    {
                        const uint32_t v = (highImm << 16) + static_cast<uint32_t>(static_cast<int32_t>(static_cast<int16_t>(w & 0xFFFFu))) + s;
                        if (known)
                        {
                            if (highAt != SIZE_MAX) put(highAt, (word(highAt) & 0xFFFF0000u) | (((v + 0x8000u) >> 16) & 0xFFFFu));
                            put(pos, (w & 0xFFFF0000u) | (v & 0xFFFFu));
                            if (local && section == 5u && inText(v)) entries.insert(v);
                        }
                        highAt = SIZE_MAX;
                        if (code) o.section.relocs.push_back({ address, known ? v : 0u, 6u });
                    }
                    else  // R_MIPS_32: un puntero a codigo desde .data es una funcion; desde .rodata, de una tabla de saltos
                    {
                        if (known) put(pos, w + s);
                        if (known && inText(w + s)) (table == 3 ? entries : tableTargets).insert(w + s);
                    }
                }
            }
            if (!valid) continue;
            for (uint32_t t : tableTargets) if (!exported.count(t)) entries.erase(t);
            if (entries.empty()) entries.insert(vram);
            const uint32_t first = *entries.begin();
            for (const auto& call : externalCalls)
                put(call.first, (call.second ? 0x08000000u : 0x0C000000u) | ((first >> 2) & 0x03FFFFFFu));

            o.section.vram = vram;
            o.section.textEnd = textEnd;
            o.section.size = static_cast<uint32_t>(image.size());
            o.section.packedRom = static_cast<uint32_t>(at);
            o.section.entries.assign(entries.begin(), entries.end());
            o.section.tableTargets.assign(tableTargets.begin(), tableTargets.end());
            std::sort(o.section.relocs.begin(), o.section.relocs.end(), [](const SectionReloc& x, const SectionReloc& y) { return x.vram < y.vram; });
            o.bytes = std::move(image);
            vram = (vram + o.section.size + static_cast<uint32_t>((bss + 0xFFFFu) & ~0xFFFFu) + 0xFFFFu) & ~0xFFFFu;
            overlays.push_back(std::move(o));
        }
        return region;
    }

    // Funciones de un overlay: de cada comienzo probado a su retorno; el codigo que queda entre una y la
    // siguiente es otra funcion (a la que nadie llama por su direccion)
    std::vector<std::pair<uint32_t, uint32_t>> overlayFunctions(const std::vector<uint8_t>& image, const CodeSection& s)
    {
        auto word = [&](uint32_t vram) { return Bytes{ image.data(), image.size() }.word(s.rom + (vram - s.vram)); };
        std::vector<std::pair<uint32_t, uint32_t>> functions;
        size_t next = 0;
        for (uint32_t start = s.vram; start < s.textEnd;)
        {
            while (next < s.entries.size() && s.entries[next] <= start) ++next;
            const uint32_t limit = next < s.entries.size() ? s.entries[next] : s.textEnd;
            if (word(start) == 0 && !std::binary_search(s.entries.begin(), s.entries.end(), start)) { start += 4; continue; }
            uint32_t farthest = start, end = limit;
            for (uint32_t cur = start; cur + 4 <= limit; cur += 4)
            {
                const uint32_t insn = word(cur), op = insn >> 26;
                const bool branch = (op >= 0x04 && op <= 0x07) || (op >= 0x14 && op <= 0x17) || op == 0x01 ||
                                    (op == 0x11 && ((insn >> 21) & 0x1Fu) == 0x08);
                const uint32_t target = cur + 4 + static_cast<uint32_t>(static_cast<int32_t>(static_cast<int16_t>(insn & 0xFFFFu)) * 4);
                if (branch) farthest = (std::max)(farthest, target);
                if (op == 0 && (insn & 0x3Fu) == 0x08u && insn != kJrRaWord)  // salto por tabla
                    for (auto it = std::lower_bound(s.tableTargets.begin(), s.tableTargets.end(), start);
                         it != s.tableTargets.end() && *it < limit; ++it) farthest = (std::max)(farthest, *it);
                const bool jumpsBack = (insn >> 16) == 0x1000u && (insn & 0x8000u) != 0;
                if ((insn == kJrRaWord || op == 0x02 || jumpsBack) && cur >= farthest) { end = (std::min)(cur + 8, limit); break; }
            }
            functions.push_back({ start, end - start });
            start = end;
        }
        // Un modulo USO puede llevar microcodigo del RSP entre su codigo (el programa principal de 1080): no son
        // funciones de la CPU. Se reconoce por el coprocesador 2 y los saltos a la IMEM, que la CPU no tiene
        if (s.uso)
        {
            std::vector<std::pair<uint32_t, uint32_t>> spans;  // tramos de microcodigo {inicio, fin}
            for (const auto& fn : functions)
                for (uint32_t at = fn.first; at < fn.first + fn.second; at += 4)
                {
                    const uint32_t w = word(at), op = w >> 26;
                    if (op != 0x12u && op != 0x32u && op != 0x3Au && !(op == 0x03u && ((w << 2) & 0x0FFFE000u) == 0x04000000u)) continue;
                    if (!spans.empty() && fn.first <= spans.back().second + 0x400u) spans.back().second = fn.first + fn.second;
                    else spans.push_back({ fn.first, fn.first + fn.second });
                    break;
                }
            auto microcode = [&](const std::pair<uint32_t, uint32_t>& fn) {
                for (uint32_t at = fn.first; at < fn.first + fn.second; at += 4)
                    if ((word(at) >> 16) == 0x27BDu && (word(at) & 0x8000u)) return false;  // prologo: es de la CPU
                return std::any_of(spans.begin(), spans.end(), [&](const auto& span) { return fn.first >= span.first && fn.first < span.second; });
            };
            functions.erase(std::remove_if(functions.begin(), functions.end(), microcode), functions.end());
        }
        return functions;
    }

    // LZ del arranque de Electronic Arts (World Cup 98: su motor y sus tres programas). Sin marca: 4 bytes con el tamano y
    // tandas de literales y copias. Los campos cortos salen de dos en dos bits de un byte que se pide cuando hace falta
    bool decompressEaLz(const Bytes& rom, size_t off, std::vector<uint8_t>& out)
    {
        if (off + 6 > rom.n) return false;
        const size_t size = rom.word(off);
        if (size < 64 || size > 0x400000u) return false;
        size_t at = off + 4;
        bool failed = false;
        auto get = [&]() -> uint32_t { if (at >= rom.n) { failed = true; return 1; } return rom.d[at++]; };
        uint32_t flags = 0, used = 0;
        auto two = [&]() -> uint32_t {
            if (!used) flags = get();
            used = (used + 2) & 7u;
            const uint32_t v = flags & 3u;
            flags >>= 2;
            return v;
        };
        out.clear(); out.reserve(size + 0x100);
        while (out.size() < size && !failed)
        {
            size_t literals = two();
            if (!literals)
            {
                uint32_t n = get();
                if (!n)
                {
                    uint32_t b = 0;
                    do { literals += 0xFFu; b = get(); } while (!b && !failed && literals < size);
                    n = b;
                }
                literals += n + 1u;
            }
            else if (literals == 3u)
            {
                literals = two() + 3u;
                if (literals == 6u) literals = two() + 6u;
            }
            for (size_t k = 0; k < literals && !failed; ++k) out.push_back(static_cast<uint8_t>(get()));
            // Copias seguidas mientras la orden lleve el bit 7
            while (out.size() < size && !failed)
            {
                const uint32_t c = get();
                size_t back = 0, count = 0;
                if ((c & 0x60u) != 0x60u)
                {
                    back = c & 0x1Fu;
                    back |= two() << 5; back |= two() << 7;
                    if ((c & 0x60u) == 0u) count = 2;
                    else if ((c & 0x60u) == 0x20u) { const uint32_t t = two(); back |= (t & 1u) << 9; count = (t >> 1) + 3u; }
                    else count = two() + 5u;
                }
                else if ((c & 0x78u) != 0x78u)
                {
                    back = c & 7u; back += static_cast<size_t>(get()) << 3;
                    if ((c & 0x78u) == 0x70u) { count = two(); count |= two() << 2; count += 9u; }
                    else
                    {
                        back |= two() << 11;
                        if ((c & 0x78u) == 0x60u) { const uint32_t t = two(); back |= (t & 1u) << 13; count = (t >> 1) + 3u; }
                        else count = two() + 5u;
                    }
                }
                else if ((c & 0x7Eu) != 0x7Eu)
                {
                    back = c & 1u; back += static_cast<size_t>(get()) << 1;
                    const uint32_t y = get();
                    if ((c & 0x7Eu) == 0x78u) { back |= (y & 0x3Fu) << 9; count = (y >> 6) + 4u; }
                    else if ((c & 0x7Eu) == 0x7Au) { back |= (y & 0x1Fu) << 9; back += 0x800u; count = (y >> 5) + 8u; }
                    else { back |= (y & 7u) << 9; count = (y >> 3) + 0x10u; }
                }
                else if (c & 1u)
                {
                    const uint32_t x = get(), y = get();
                    back = (static_cast<size_t>(y) << 7) + (x & 0x7Fu);
                    count = get();
                    if (!(x & 0x80u)) { count |= two() << 8; count |= two() << 10; }
                    count += 5u;
                }
                else
                {
                    const uint32_t x = get(), y = get();
                    back = x | ((y & 7u) << 8);
                    count = y >> 3; count |= two() << 5; count += 0x19u;
                }
                ++back;
                if (back > out.size() || out.size() + count > size + 0x100u) return false;
                for (size_t k = 0; k < count; ++k) out.push_back(out[out.size() - back]);
                if (!(c & 0x80u)) break;
            }
        }
        if (failed || out.size() < size) return false;
        out.resize(size);  // la ultima orden puede pasarse en un byte
        return true;
    }

    // Tabla de modulos que ese arranque lee: registros de 16 bytes {posicion en la ROM, direccion, tamano, 0}. La
    // posicion empieza con el mismo tamano, y solo se admite si descomprime entero
    std::vector<CompressedCode> findEaModules(const Bytes& rom)
    {
        std::vector<CompressedCode> found;
        std::vector<uint8_t> out;
        for (size_t at = 0x1000; at + 16 <= rom.n && at < 0x100000u && found.size() < 32; at += 4)
        {
            const uint32_t src = rom.word(at), vram = rom.word(at + 4), size = rom.word(at + 8);
            if (size < 0x1000u || size > 0x400000u || vram < 0x80000400u || vram >= 0x80800000u || (vram & 3u) ||
                src < 0x1000u || (src & 1u) || static_cast<size_t>(src) + 8 > rom.n || rom.word(at + 12) != 0 ||
                rom.word(src) != size || !decompressEaLz(rom, src, out))
                continue;
            uint32_t returns = 0;
            for (size_t p = 0; p + 4 <= out.size(); p += 4) returns += Bytes{ out.data(), out.size() }.word(p) == kJrRaWord;
            if (returns >= 2) found.push_back({ "EALZ", src, size, returns, vram });
        }
        return found;
    }

    std::vector<CompressedCode> findCompressedCode(const Bytes& rom, uint32_t counts[9], TaskProgress* task)
    {
        std::vector<CompressedCode> found;
        std::vector<uint32_t> weak;  // direccion poco votada de cada bloque sin direccion segura
        std::vector<uint8_t> out;
        const char* names[9] = { "MIO0", "Yay0", "Yaz0", "RZIP", "GZIP", "1173", "RNC", "ZLIB", "RefPack" };
        size_t pagedEnd = 0;  // los bloques 0x1173 no van alineados y una cadena de paginas es un solo bloque
        size_t zlibEnd = 0;   // los flujos zlib tampoco van alineados a 4; dentro de uno no se busca otro
        size_t refPackEnd = 0;  // ni los RefPack
        for (size_t off = 0x1000; off + 18 <= rom.n; off += 2)
        {
            if ((off & 0xFFFEu) == 0)
            {
                if (taskCancelled(task)) break;
                taskAdvance(task, static_cast<double>(off) / static_cast<double>(rom.n));
            }
            int kind = -1;
            size_t next = 0;
            if (rom.d[off] == 0x11 && rom.d[off + 1] == 0x73)
            {
                if (off < pagedEnd || !decompressPaged(rom, off, out, &next)) continue;
                kind = 5;
                pagedEnd = next;
            }
            else if (off >= zlibEnd && isZlib(rom, off) && decompressZlib(rom, off, out, &next))
            {
                kind = 7;
                zlibEnd = next;
            }
            else if (off >= refPackEnd && isRefPack(rom, off) && decompressRefPack(rom, off, out, &next))
            {
                kind = 8;
                refPackEnd = next;
            }
            else
            {
                if (off & 3u) continue;
                if (rom.d[off] == 'M' || rom.d[off] == 'Y')
                    { for (int k = 0; k < 3; ++k) if (std::memcmp(rom.d + off, names[k], 4) == 0) kind = k; }
                else if (rom.d[off] == 0x11 && rom.d[off + 1] == 0x72) kind = 3;
                else if (isGzip(rom, off)) kind = 4;
                else if (isRnc(rom, off)) kind = 6;
                if (kind < 0 || !decompressBlock(rom, off, out)) continue;
            }
            ++counts[kind];
            const Bytes block{ out.data(), out.size() };
            uint32_t returns = 0, prologues = 0, saves = 0;
            for (size_t p = 0; p + 4 <= block.n; p += 4)
            {
                const uint32_t w = block.word(p);
                returns += w == kJrRaWord; prologues += isPrologue(w); saves += (w >> 16) == 0xAFBFu;  // sw ra, N(sp)
            }
            if (returns < 2 || !prologues || !saves || returns * 400u < block.n / 4) continue;
            const Vote v = voteBase(block, 0, block.n & ~static_cast<size_t>(3));
            found.push_back({ names[kind], static_cast<uint32_t>(off), static_cast<uint32_t>(out.size()), returns, confident(v) ? v.base : 0u });
            weak.push_back(confident(v) ? 0u : v.votes);
        }
        // Un bloque pequeno puede reunir pocos votos: se acepta su mejor direccion si es la de otros dos bloques
        // seguros (overlays que se turnan en la misma zona)
        std::map<uint32_t, uint32_t> shared;  // direccion -> bloques seguros que la usan
        for (size_t i = 0; i < found.size(); ++i) if (found[i].vram && !weak[i]) ++shared[found[i].vram];
        for (size_t i = 0; i < found.size(); ++i)
        {
            if (found[i].vram || weak[i] < 4 || !decompressBlock(rom, found[i].rom, out)) continue;
            const Bytes block{ out.data(), out.size() };
            for (const auto& s : shared)
                if (s.second >= 2 && votesFor(block, s.first) >= weak[i]) { found[i].vram = s.first; break; }
        }
        return found;
    }
}

// Cada bloque comprimido con codigo y direccion deducida se anade descomprimido al final de la imagen de
// recompilacion y se trata como una seccion mas
// Destino bajo (0x00100000-0x007FFFFF) del `jr` / `jalr` de un arranque minimo, o 0. El de NFL Quarterback Club mapea
// el principio de la RAM en la direccion virtual 0x00100000, descomprime alli el programa y salta a el
static uint32_t lowEntry(const uint8_t* data, size_t size, const CodeSection& boot)
{
    if (boot.textEnd - boot.vram >= 0x8000u) return 0;
    const Bytes rom{ data, size };
    uint32_t regs[32] = {};
    const size_t end = (std::min)(size, static_cast<size_t>(boot.rom) + (boot.textEnd - boot.vram));
    for (size_t off = boot.rom; off + 4 <= end; off += 4)
    {
        const uint32_t w = rom.word(off), op = w >> 26, rs = (w >> 21) & 31u, rt = (w >> 16) & 31u;
        if (op == 0x0F) regs[rt] = w << 16;
        else if (op == 0x0D) regs[rt] = regs[rs] | (w & 0xFFFFu);
        else if (op == 0x09) regs[rt] = regs[rs] + static_cast<uint32_t>(static_cast<int32_t>(static_cast<int16_t>(w & 0xFFFFu)));
        else if (op == 0 && ((w & 0x3Fu) == 0x08u || (w & 0x3Fu) == 0x09u) && rs != 31u && regs[rs] >= 0x00100000u && regs[rs] < 0x00800000u)
            return regs[rs];
    }
    return 0;
}

void RomAnalyzer::addCompressedSections(const uint8_t* data, size_t size, const std::vector<uint32_t>& skip)
{
    constexpr size_t kMaxBlocks = 64;
    recompRom_.clear();
    if (sections_.empty())
    {
        // Arranques tan pequenos que no reunen votos (Turok): si hay un bloque grande con codigo y direccion segura,
        // el principal es el primer grupo de retornos de la ROM, donde lo carga el hardware
        const bool large = std::any_of(compressed_.begin(), compressed_.end(),
                                       [](const CompressedCode& c) { return c.vram && c.size > 0x40000u; });
        const Bytes boot{ data, (std::min)(size, static_cast<size_t>(0x11000)) };
        const std::vector<Cluster> clusters = large ? findCodeClusters(boot, 0x1000, 2) : std::vector<Cluster>();
        if (clusters.empty() || clusters.front().start >= 0x2000) return;  // sin principal no hay con que enlazarlos
        CodeSection first;
        first.rom = 0x1000;
        first.vram = header_.loadAddress;
        first.textEnd = first.vram + static_cast<uint32_t>(clusters.front().textEnd - 0x1000);
        first.size = static_cast<uint32_t>(size - 0x1000) & ~3u;
        sections_.push_back(first);
    }
    const CodeSection primary = sections_.front();
    const Bytes rom{ data, size };
    std::vector<std::vector<uint8_t>> added;
    std::vector<uint32_t> addedAt;
    uint32_t block = 0;
    for (const CodeSection& s : sections_) block = (std::max)(block, s.block);
    const uint32_t entry = lowEntry(data, size, primary);
    lowProgram_ = entry && std::any_of(compressed_.begin(), compressed_.end(),
                                       [&](const CompressedCode& c) { return c.vram == (0x80000000u | entry); }) ? entry & 0xFFF00000u : 0u;
    for (const CompressedCode& c : compressed_)
    {
        if (taskCancelled(task_)) break;
        taskAdvance(task_, static_cast<double>(&c - compressed_.data()) / static_cast<double>(compressed_.size()));
        if (!c.vram || added.size() >= kMaxBlocks || std::binary_search(skip.begin(), skip.end(), c.rom)) continue;
        std::vector<uint8_t> out;
        if (c.format == "EALZ" ? !decompressEaLz(rom, c.rom, out) : !decompressBlock(rom, c.rom, out)) continue;
        out.resize((out.size() + 15u) & ~static_cast<size_t>(15), 0);
        const uint64_t end = static_cast<uint64_t>(c.vram) + out.size();
        if (!isCodeRange(c.vram, end)) continue;
        // Pisaria el codigo principal, salvo que este sea un arranque minimo que el propio juego sobrescribe
        // (entonces comparten direccion y el runtime elige segun lo que haya en RDRAM)
        const bool tinyBoot = primary.textEnd - primary.vram < 0x8000u && out.size() > 0x40000u && c.vram >= primary.vram + 0x400u;
        // Los modulos de un programa en direcciones bajas acaban fuera de KSEG0: no pisan al arranque
        if (c.vram < primary.textEnd && end > primary.vram && !tinyBoot && !(lowProgram_ && c.vram >= 0x80100000u)) continue;
        const Bytes bytes{ out.data(), out.size() };
        size_t textStart = 0, textEnd = 0;
        for (const Cluster& k : findCodeClusters(bytes, 0, 2))
        {
            // El codigo va al principio del bloque; los grupos posteriores solo cuentan si estan cerca. Los modulos de
            // Electronic Arts llevan datos grandes entre tramos de codigo (el menu de World Cup 98)
            if (textEnd && k.start > textEnd + 0x8000 && c.format != "EALZ") break;
            // Un programa entero en zlib (Resident Evil 2) lleva delante el microcodigo del RSP, cuyos saltos pasan por
            // `jal` al arranque y parten sus funciones: su seccion empieza en el primer codigo de la CPU
            if (!textEnd && (c.format == "ZLIB" || c.format == "EALZ")) textStart = k.start;
            textEnd = k.textEnd;
        }
        if (!textEnd) continue;
        if (c.format == "RZIP" || c.format == "GZIP")
        {
            if (c.format == "RZIP") appendRzipData(rom, c.rom, out);
            else appendGzipData(rom, c.rom, out);
            out.resize((out.size() + 15u) & ~static_cast<size_t>(15), 0);
            if (!isCodeRange(c.vram, static_cast<uint64_t>(c.vram) + out.size())) continue;
        }
        bool duplicate = false;
        for (size_t i = 0; i < added.size(); ++i) duplicate = duplicate || (addedAt[i] == c.vram && added[i] == out);
        if (duplicate) continue;

        if (recompRom_.empty()) { recompRom_.assign(data, data + size); recompRom_.resize((size + 15u) & ~static_cast<size_t>(15), 0); }
        // Los programas de Electronic Arts se turnan detras del motor y sus tablas de saltos estan en los datos de este:
        // delante de cada uno va esa copia, para que N64Recomp las lea a la misma distancia que en memoria
        if (c.format == "EALZ")
            for (size_t i = 0; i < added.size(); ++i)
            {
                const uint64_t residentEnd = static_cast<uint64_t>(addedAt[i]) + added[i].size();
                if (addedAt[i] >= c.vram || residentEnd < c.vram || residentEnd > c.vram + 16u) continue;
                recompRom_.insert(recompRom_.end(), added[i].begin(), added[i].begin() + (c.vram - addedAt[i]));
                break;
            }
        CodeSection s;
        s.rom = static_cast<uint32_t>(recompRom_.size() + textStart);
        s.vram = c.vram + static_cast<uint32_t>(textStart);
        s.size = static_cast<uint32_t>(out.size() - textStart);
        // Sin el relleno: el motor acaba justo donde empiezan sus programas y no debe contarse como solapado con ellos
        if (c.format == "EALZ") s.size = static_cast<uint32_t>(c.size - textStart) & ~3u;
        s.textEnd = c.vram + static_cast<uint32_t>(textEnd);
        s.block = ++block;
        s.packedRom = c.rom;
        s.linked = c.format == "EALZ";
        recompRom_.insert(recompRom_.end(), out.begin(), out.end());
        sections_.push_back(s);
        addedAt.push_back(c.vram);
        added.push_back(std::move(out));
    }
}

// Justo despues del codigo de arranque va, comprimido, el segmento de datos (0x1172 + DEFLATE o 0x1173 + tamano +
// DEFLATE), que el juego descomprime donde lo habria dejado IPL3. El recompilador busca cada tabla de saltos a la
// misma distancia de su funcion que en memoria, asi que se copia en esa posicion respecto a cada seccion paginada
void RomAnalyzer::addPagedData(const uint8_t* data, size_t size)
{
    pagedDataVram_ = 0;
    pagedData_.clear();
    if (sections_.empty() || sections_.front().vram >= 0x80000000u) return;
    const Bytes rom{ data, size };
    const CodeSection primary = sections_.front();
    const size_t codeEnd = (primary.rom + static_cast<size_t>(primary.textEnd - primary.vram)) & ~static_cast<size_t>(15);
    for (size_t at = codeEnd; at < codeEnd + 0x100 && at + 8 <= rom.n && pagedData_.empty(); at += 2)
    {
        std::vector<uint8_t> out;
        if (rom.d[at] == 0x11 && rom.d[at + 1] == 0x72)
        {
            if (!Inflater(rom.d + at + 2, rom.n - at - 2, out, 0x400000u, false).run()) continue;
        }
        else if (rom.d[at] != 0x11 || rom.d[at + 1] != 0x73 || !decompressPaged(rom, at, out)) continue;
        if (out.size() < 0x1000) continue;
        pagedData_ = std::move(out);
        pagedDataVram_ = header_.loadAddress + static_cast<uint32_t>(at - 0x1000);
    }
    if (pagedData_.empty()) return;
    for (size_t i = 0; i < sections_.size(); ++i)
    {
        const CodeSection s = sections_[i];
        if (!isPaged(s.vram) || pagedDataVram_ < s.vram - 0x01100000u) continue;
        const uint64_t at = static_cast<uint64_t>(s.rom) + static_cast<uint32_t>(pagedDataVram_ - s.vram);
        if (recompRom_.empty()) recompRom_.assign(data, data + size);
        if (at < recompRom_.size() || at + pagedData_.size() > 0x04000000ull) continue;
        recompRom_.resize(static_cast<size_t>(at), 0);
        recompRom_.insert(recompRom_.end(), pagedData_.begin(), pagedData_.end());
    }
}

// Ultimo recurso para los juegos cuyo codigo no se encuentra en la ROM (compresion propia o cifrado): se ejecuta
// su arranque y se recoge de la RDRAM el codigo que el propio juego deja alli. Cada tramo es una seccion mas, como
// un bloque comprimido, y el runtime lo reconoce por sus instrucciones
std::string RomAnalyzer::addBootSnapshotSections(const uint8_t* data, size_t size)
{
    size_t known = 0;
    for (const CodeSection& s : sections_)
        if (s.recompile && !s.overlay) known += s.textEnd - s.vram;
    if (known >= 0x18000u || size < 0x2000) return {};
    const BootSnapshot snap = runBootEmulation(data, size, header_.loadAddress, header_.cic, 900000000ull, 200000000ull, task_);
    if (taskCancelled(task_) || snap.executed.empty()) return {};
    const Bytes ram{ snap.ram.data(), snap.ram.size() };
    const Bytes rom{ data, size };
    const size_t boot = header_.loadAddress & 0x7FFFFFu;

    std::vector<Cluster> changed, unchanged;
    const std::vector<Cluster> found = findCodeClusters(ram, 0x400, 2);
    for (const Cluster& c : found)
    {
        const auto first = std::lower_bound(snap.executed.begin(), snap.executed.end(), static_cast<uint32_t>(c.start));
        const auto last = std::lower_bound(first, snap.executed.end(), static_cast<uint32_t>(c.textEnd));
        const Vote v = voteBase(ram, c.start, c.textEnd);
        const bool inPlace = confident(v) && v.base == 0x80000000u + static_cast<uint32_t>(c.start);
        if (last - first < 8 && !inPlace) continue;  // datos con aspecto de codigo
        const size_t at = 0x1000 + (c.start - boot), length = c.textEnd - c.start;
        const bool fromRom = c.start >= boot && c.textEnd <= boot + 0x100000u && at + length <= rom.n &&
                             std::memcmp(ram.d + c.start, rom.d + at, length) == 0;
        (fromRom ? unchanged : changed).push_back(c);
    }
    if (changed.empty() && unchanged.empty()) return {};

    // Sin segmento deducido se recompila la ROM entera como si se cargara de corrido: solo se sustituye si el
    // arranque recupera al menos tantos retornos de funcion como los que se ven asi
    if (sections_.empty())
    {
        auto returns = [](const Bytes& b, size_t from, size_t to) {
            size_t n = 0;
            for (size_t at = from; at + 4 <= to; at += 4) n += b.word(at) == 0x03E00008u;
            return n;
        };
        size_t recovered = 0;
        for (const std::vector<Cluster>* list : { &changed, &unchanged })
            for (const Cluster& c : *list) recovered += returns(ram, c.start, c.textEnd);
        if (recovered < returns(rom, 0x1000, (std::min)(rom.n, static_cast<size_t>(0x401000)))) return {};  // lo que recorre scanFunctions
    }

    if (sections_.empty())
    {
        CodeSection first;
        first.rom = 0x1000;
        first.vram = header_.loadAddress;
        first.textEnd = first.vram + 0x100;
        first.size = static_cast<uint32_t>(size - 0x1000) & ~3u;
        sections_.push_back(first);
    }
    // El arranque que IPL3 copia tal cual puede llegar mas lejos de lo deducido en la ROM
    for (const Cluster& c : unchanged)
    {
        CodeSection& primary = sections_.front();
        const uint32_t vram = 0x80000000u + static_cast<uint32_t>(c.start), end = 0x80000000u + static_cast<uint32_t>(c.textEnd);
        if (vram <= primary.textEnd + 0x8000u && end > primary.textEnd) primary.textEnd = end;
    }

    // Lo que IPL3 deja en RAM lejos del arranque y no cambia (NBA Courtside: libultra, el motor y las tablas de saltos,
    // detras del codigo descomprimido) tambien es programa: secciones con los bytes de la propia ROM
    std::vector<Cluster> resident;
    for (const Cluster& c : unchanged)
    {
        const uint32_t vram = 0x80000000u + static_cast<uint32_t>(c.start), end = 0x80000000u + static_cast<uint32_t>(c.textEnd);
        if (std::none_of(sections_.begin(), sections_.end(),
                [&](const CodeSection& s) { return s.recompile && !s.overlay && vram < s.textEnd && s.vram < end; }))
            resident.push_back(c);
    }

    // Codigo sin ejecutar durante el arranque que llena sin huecos el espacio entre dos tramos: es el mismo programa
    auto bridged = [&](size_t from, size_t to) {
        for (const Cluster& c : found)
            if (c.textEnd > from && c.start <= from + 0x100) from = c.textEnd;
        return from + 0x100 >= to;
    };
    uint32_t block = 0;
    for (const CodeSection& s : sections_) block = (std::max)(block, s.block);
    size_t added = 0, bytes = 0;
    for (size_t i = 0; i < changed.size() && added < 32;)
    {
        size_t j = i;
        while (j + 1 < changed.size() && (changed[j + 1].start <= changed[j].textEnd + 0x8000 || bridged(changed[j].textEnd, changed[j + 1].start))) ++j;
        const size_t start = changed[i].start & ~static_cast<size_t>(15), end = (changed[j].textEnd + 15) & ~static_cast<size_t>(15);
        i = j + 1;
        // Detras del codigo van sus datos de solo lectura (tablas de saltos)
        size_t tail = (std::min)(end + 0x40000, ram.n);
        if (i < changed.size()) tail = (std::min)(tail, (std::max)(end, changed[i].start & ~static_cast<size_t>(15)));
        for (const Cluster& c : resident)
            if (c.start >= end) tail = (std::min)(tail, (std::max)(end, c.start & ~static_cast<size_t>(15)));
        if (end <= start || tail < end) continue;
        if (recompRom_.empty()) recompRom_.assign(data, data + size);
        recompRom_.resize((recompRom_.size() + 15u) & ~static_cast<size_t>(15), 0);
        CodeSection s;
        s.rom = static_cast<uint32_t>(recompRom_.size());
        s.vram = 0x80000000u + static_cast<uint32_t>(start);
        s.textEnd = 0x80000000u + static_cast<uint32_t>(end);
        s.size = static_cast<uint32_t>(tail - start) & ~3u;
        s.block = ++block;
        // Detras del ultimo bloque va ademas la RAM hasta los datos del programa fijo: N64Recomp lee las tablas de saltos a
        // la misma distancia de la funcion en la imagen que en memoria
        size_t stored = s.size;
        if (i >= changed.size() && !resident.empty() && resident.back().textEnd > end)
            stored = (std::max)(stored, (std::min)(resident.back().textEnd + 0x40000, ram.n) - start);
        recompRom_.insert(recompRom_.end(), ram.d + start, ram.d + start + stored);
        sections_.push_back(s);
        ++added;
        bytes += end - start;
    }
    for (size_t i = 0; i < resident.size() && added < 32;)
    {
        size_t j = i;
        while (j + 1 < resident.size() && resident[j + 1].start <= resident[j].textEnd + 0x8000) ++j;
        const size_t start = resident[i].start & ~static_cast<size_t>(15), end = (resident[j].textEnd + 15) & ~static_cast<size_t>(15);
        i = j + 1;
        size_t tail = (std::min)(end + 0x40000, boot + 0x100000u);
        if (i < resident.size()) tail = (std::min)(tail, (std::max)(end, resident[i].start & ~static_cast<size_t>(15)));
        for (const Cluster& c : changed)
            if (c.start >= end) tail = (std::min)(tail, (std::max)(end, c.start & ~static_cast<size_t>(15)));
        CodeSection s;
        s.rom = static_cast<uint32_t>(0x1000 + (start - boot));
        s.vram = 0x80000000u + static_cast<uint32_t>(start);
        s.textEnd = 0x80000000u + static_cast<uint32_t>(end);
        s.size = static_cast<uint32_t>(tail - start) & ~3u;
        if (tail < end || s.rom + static_cast<size_t>(s.size) > rom.n) continue;
        if (recompRom_.empty()) recompRom_.assign(data, data + size);
        sections_.push_back(s);
        ++added;
        bytes += end - start;
    }
    return "Arranque emulado (" + std::to_string(snap.instructions / 1000000) + " millones de instrucciones): " +
           std::to_string(added) + " secciones nuevas en RDRAM, " + std::to_string(bytes / 1024) + " KB de codigo";
}

void RomAnalyzer::detectSections(const uint8_t* data, size_t size)
{
    const Bytes rom{ data, size };
    taskStep(task_, "Buscando el código principal", 0.02f, 0.08f);
    sections_ = detectCodeSections(rom, header_.loadAddress, header_.cic);
    uint32_t counts[9] = {};
    taskStep(task_, "Buscando bloques comprimidos", 0.08f, 0.38f);
    compressed_ = findCompressedCode(rom, counts, task_);
    for (CompressedCode& c : findEaModules(rom)) compressed_.push_back(std::move(c));
    if (taskCancelled(task_)) return;
    taskStep(task_, "Buscando overlays reubicables", 0.38f, 0.42f);
    std::vector<RelocOverlay> overlays = findRelocatableOverlays(rom);
    findModuleOverlays(rom, overlays);
    const std::pair<size_t, size_t> uso = findUsoModules(rom, overlays);
    const bool hasUso = std::any_of(overlays.begin(), overlays.end(), [](const RelocOverlay& o) { return o.section.uso; });
    if (hasUso)
    {
        // Lo que se habia tomado por codigo fijo o comprimido dentro de los modulos es parte de ellos
        auto inside = [&](size_t at) { return at >= uso.first && at < uso.second; };
        if (!sections_.empty())
            sections_.erase(std::remove_if(sections_.begin() + 1, sections_.end(), [&](const CodeSection& s) { return inside(s.rom); }), sections_.end());
        compressed_.erase(std::remove_if(compressed_.begin(), compressed_.end(), [&](const CompressedCode& c) { return inside(c.rom); }), compressed_.end());
    }
    std::vector<uint32_t> overlayRoms;
    for (const RelocOverlay& o : overlays) overlayRoms.push_back(o.section.packedRom);
    std::sort(overlayRoms.begin(), overlayRoms.end());
    if (taskCancelled(task_)) return;
    taskStep(task_, "Descomprimiendo bloques con código", 0.42f, 0.52f);
    addCompressedSections(data, size, overlayRoms);
    if (taskCancelled(task_)) return;
    // Juegos con codigo paginado en 0x7F000000: lo demas se ejecuta a traves de la TLB en 0x70000000 (las llamadas
    // entre ambos solo cuadran asi). Los programas de la parte baja de la RAM pasan a esa direccion
    // Solo con una seccion paginada claramente real (muchos destinos coincidentes o un bloque descomprimido grande)
    if (std::any_of(sections_.begin(), sections_.end(), [](const CodeSection& s) {
            return isPaged(s.vram) && (s.votes >= 100 || (s.block && s.size >= 0x40000u));
        }))
    {
        for (CodeSection& s : sections_)
            if (s.vram >= 0x80000400u && s.vram < 0x80800000u) { s.vram -= 0x10000000u; s.textEnd -= 0x10000000u; }
    }
    else
    {
        sections_.erase(std::remove_if(sections_.begin(), sections_.end(), [](const CodeSection& s) { return isPaged(s.vram); }),
                        sections_.end());
    }
    // Cada overlay reubicable se anade tambien a la imagen de recompilacion
    uint32_t overlayCount = 0;
    for (RelocOverlay& o : overlays)
    {
        if (sections_.empty()) break;
        if (recompRom_.empty()) recompRom_.assign(data, data + size);
        recompRom_.resize((recompRom_.size() + 15u) & ~static_cast<size_t>(15), 0);
        o.section.rom = static_cast<uint32_t>(recompRom_.size());
        o.section.overlay = ++overlayCount;
        recompRom_.insert(recompRom_.end(), o.bytes.begin(), o.bytes.end());
        sections_.push_back(std::move(o.section));
    }

    addPagedData(data, size);
    taskStep(task_, "Arrancando el juego en el emulador interno", 0.52f, 0.93f);
    // Con modulos USO el codigo ya esta entero: lo que el arranque dejaria en RDRAM es una copia ya reubicada de ellos
    const std::string emulated = hasUso ? std::string() : addBootSnapshotSections(data, size);
    if (taskCancelled(task_)) return;

    // Los modulos de un programa asi viven en 0x00100000, 0x00200000, 0x00300000...: con su direccion real cuadran sus
    // `jal`, tablas de saltos y punteros, y el runtime los encuentra por la direccion que usa el juego
    if (lowProgram_)
        for (size_t i = 1; i < sections_.size(); ++i)
        {
            CodeSection& s = sections_[i];
            if (s.overlay || s.vram < 0x80100000u - 0x100u || s.vram >= 0x80800000u) continue;
            s.vram &= 0x7FFFFFFFu;
            s.textEnd &= 0x7FFFFFFFu;
        }

    detectionLog_.clear();
    auto hex = [](uint32_t v) { std::ostringstream s; s << "0x" << std::hex << std::uppercase << v; return s.str(); };
    detectionLog_.push_back("Arranque: CIC " + (header_.cic ? std::to_string(header_.cic) : std::string("desconocido")) +
        ", entrada de cabecera " + hex(header_.entryPoint) + ", carga en " + hex(header_.loadAddress));
    if (sections_.empty()) detectionLog_.push_back("Secciones: no se pudo deducir el segmento principal; se usa el punto de entrada.");
    for (size_t i = 0; i < sections_.size(); ++i)
    {
        const CodeSection& s = sections_[i];
        if (s.overlay) continue;
        if (s.block && s.packedRom)
        {
            detectionLog_.push_back("Seccion comprimida c" + std::to_string(s.block) + ": ROM " + hex(s.packedRom) + " (" +
                std::to_string(s.size) + " bytes) -> VRAM " + hex(s.vram) + ", codigo hasta " + hex(s.textEnd));
            continue;
        }
        detectionLog_.push_back("Seccion " + std::string(i == 0 ? "principal" : "superpuesta") + ": ROM " + hex(s.rom) + " -> VRAM " + hex(s.vram) +
            ", codigo hasta " + hex(s.textEnd) + ", votos " + std::to_string(s.votes) + "/" + std::to_string(s.secondVotes) +
            (s.fromLoadReference ? ", limites segun referencia de carga" : "") + (s.recompile ? "" : " (SOLAPADA con el principal: no se recompila)") +
            (s.block ? " (comparte direccion: c" + std::to_string(s.block) + ")" : ""));
    }
    if (overlayCount) detectionLog_.push_back("Overlays reubicables: " + std::to_string(overlayCount));
    if (!emulated.empty()) detectionLog_.push_back(emulated);
    detectionLog_.push_back("Bloques comprimidos: MIO0=" + std::to_string(counts[0]) + " Yay0=" + std::to_string(counts[1]) +
        " Yaz0=" + std::to_string(counts[2]) + " RZIP=" + std::to_string(counts[3]) + " GZIP=" + std::to_string(counts[4]) + " 1173=" + std::to_string(counts[5]) + " RNC=" + std::to_string(counts[6]) +
        " ZLIB=" + std::to_string(counts[7]) + " RefPack=" + std::to_string(counts[8]) + "; parecen contener codigo: " + std::to_string(compressed_.size()) +
        "; se recompilan los que tienen direccion deducida");
    for (size_t i = 0; i < compressed_.size() && i < 12; ++i)
    {
        const CompressedCode& c = compressed_[i];
        detectionLog_.push_back("  " + c.format + " en ROM " + hex(c.rom) + ": " + std::to_string(c.size) + " bytes, " + std::to_string(c.returns) +
            " retornos" + (c.vram ? ", VRAM probable " + hex(c.vram) : ""));
    }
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

    detectSections(data, size);
    if (taskCancelled(task_)) return false;
    taskStep(task_, "Detectando funciones MIPS", 0.93f, 1.0f);
    uint32_t baseVram = mainVram();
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
            // Con el principal en 0x70000000, entry.s aun salta a la direccion KSEG0 equivalente
            if (baseVram < 0x80000000u && tgt >= 0x80000000u) tgt -= 0x10000000u;
            if (tgt >= baseVram && tgt < maxVram) { entries.insert(tgt); break; }
        }
    }
    std::set<uint32_t> calledTargets;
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
            if (target >= baseVram && target < maxVram) { entries.insert(target); calledTargets.insert(target); }
        }
    }

    // Un bootproc que programa la TLB salta al arranque real (GoldenEye): esa funcion es segura aunque dentro haya
    // direcciones que parezcan comienzos de otra
    for (uint32_t at : std::vector<uint32_t>(entries.begin(), entries.end()))
    {
        // `entries` solo tiene, por ahora, el bootproc y lo hallado por prologos y llamadas: se mira el primero
        if (at - baseVram >= 0x100u) break;
        uint32_t values[32] = {};
        bool usesTlb = false;
        for (uint32_t k = 0; k < 64 && at + k * 4 + 4 <= maxVram; ++k)
        {
            const uint32_t insn = readInstr(0x1000 + static_cast<size_t>(at + k * 4 - baseVram));
            const uint32_t op = insn >> 26, rs = (insn >> 21) & 0x1Fu, rt = (insn >> 16) & 0x1Fu;
            const uint32_t imm = insn & 0xFFFFu;
            if (insn == 0x42000002u) usesTlb = true;  // tlbwi
            else if (op == 0x0Fu) values[rt] = imm << 16;
            else if (op == 0x09u) values[rt] = values[rs] + static_cast<uint32_t>(static_cast<int32_t>(static_cast<int16_t>(imm)));
            else if (op == 0x0Du) values[rt] = values[rs] | imm;
            else if (op == 0u && (insn & 0x3Fu) == 0x08u)
            {
                const uint32_t target = (baseVram & 0xF0000000u) | (values[rs] & 0x0FFFFFFFu);
                if (usesTlb && target > at && target < maxVram)
                {
                    // Hasta su retorno, sin dejar que un falso comienzo intermedio la parta
                    uint32_t end = target, farthest = target;
                    for (uint32_t cur = target; cur + 4 <= maxVram && cur < target + 0x2000u; cur += 4)
                    {
                        const uint32_t w = readInstr(0x1000 + static_cast<size_t>(cur - baseVram));
                        const uint32_t o = w >> 26;
                        if ((o >= 0x04 && o <= 0x07) || (o >= 0x14 && o <= 0x17) || o == 0x01)
                            farthest = (std::max)(farthest, cur + 4 + static_cast<uint32_t>(static_cast<int32_t>(static_cast<int16_t>(w & 0xFFFFu)) * 4));
                        if (w == 0x03E00008u && cur >= farthest) { end = cur + 8; break; }
                    }
                    entries.erase(entries.upper_bound(target), entries.lower_bound(end));
                    entries.insert(target);
                }
                break;
            }
        }
    }

    // El hueco de retardo de un `jr ra` no puede empezar una funcion: sale de un `jal` en codigo muerto o en datos
    // (Army Men: Air Combat) y recortaria la anterior antes de que restaure la pila
    for (auto it = entries.begin(); it != entries.end();)
    {
        if (*it >= baseVram + 4 && readInstr(0x1000 + static_cast<size_t>(*it - baseVram) - 4) == 0x03E00008u) it = entries.erase(it);
        else ++it;
    }

    dropLatePrologues(entries, calledTargets, [&](uint32_t a) { return a >= baseVram && a + 4 <= maxVram ? readInstr(0x1000 + static_cast<size_t>(a - baseVram)) : 0u; });
    joinSplitFunctions(entries, [&](uint32_t a) { return a >= baseVram && a + 4 <= maxVram ? readInstr(0x1000 + static_cast<size_t>(a - baseVram)) : 0u; });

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

uint32_t RomAnalyzer::mainVram() const
{
    if (!sections_.empty()) return sections_.front().vram;
    return header_.loadAddress;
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
    taskStep(task_, "Leyendo la cabecera de la ROM", 0.0f, 0.02f);
    if (!detectFormat(romData_.data(), romData_.size())) return false;
    if (!readHeader(romData_.data(), romData_.size())) return false;
    scanFunctions(romData_.data(), romData_.size());
    return !taskCancelled(task_);
}

namespace
{
    // Segunda pasada: funciones que la deteccion por prologo/primer `jr ra` pierde:
    //  - destinos de JAL descartados porque tienen retornos tempranos;
    //  - funciones (hoja o no) que solo se alcanzan a traves de tablas de punteros.
    struct CodeRange { uint32_t vramStart; uint32_t textEnd; size_t romStart; size_t bytes = 0; };  // bytes: con datos
    // `known` (vram -> size) son las funciones ya exportadas; no se modifican.
    // Devuelve pares {vram, size} de las funciones nuevas.
    // `refLimit`: las palabras sueltas se buscan hasta ahi y en el propio bloque (otro bloque de la misma VRAM
    // apunta a sus propias funciones, no a estas)
    std::vector<std::pair<uint32_t, uint32_t>> findMissingFunctions(
        const std::vector<uint8_t>& rom, const CodeRange& range, const std::vector<CodeRange>& callers,
        const std::map<uint32_t, uint32_t>& known, size_t refLimit = SIZE_MAX, size_t ownBytes = 0, bool linked = false)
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
                const bool jumpsBack = (insn >> 16) == 0x1000u && (insn & 0x8000u) != 0;  // b hacia atras
                bool tailJump = false;  // `lui r; addiu r; jr r`: salto de cola a una direccion fija
                if ((insn >> 26) == 0 && (insn & 0x3Fu) == 0x08u && insn != kJrRa)
                {
                    const uint32_t reg = (insn >> 21) & 0x1Fu;
                    for (uint32_t back = 4; back <= 12 && cur >= start + back; back += 4)
                        tailJump = tailJump || (word(cur - back) >> 16) == (0x3C00u | reg);
                }
                if ((insn == kJrRa || (insn >> 26) == 0x02 || jumpsBack || tailJump) && cur >= farthest) return cur + 8;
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
        // Codigo enlazado en 0x00100000 / 0x00200000 + RAM (Acclaim: Re-Volt, Turok 2...): sus punteros son direcciones
        // virtuales bajas, aunque la seccion se presente en 0x80100400 / 0x80200400 (los hilos se crean con ellas). Solo las
        // constantes armadas en codigo (lui + addiu): las palabras sueltas de datos darian funciones falsas (Armorines)
        const bool linkedLow = range.romStart == 0x1000 && lo >= 0x80100000u && lo < 0x80200000u;  // 1 MiB: Re-Volt (con 2 MiB se vieron funciones falsas)
        auto addRef = [&](uint32_t v, bool code = false)
        {
            if (linkedLow && code && v >= 0x400u && v < 0x00800000u) v |= 0x80000000u;
            if (v >= lo && v < hi && (v & 3u) == 0) refs.insert(v);
        };
        for (size_t off = 0x1000; off + 4 <= (std::min)(rom.size(), refLimit); off += 4) addRef(romWord(off));
        if (range.romStart >= refLimit)
            for (size_t off = range.romStart; off + 4 <= (std::min)(rom.size(), range.romStart + ownBytes); off += 4) addRef(romWord(off));
        // Los datos de otro bloque que puede estar cargado a la vez apuntan a funciones de este (tablas del modulo
        // residente hacia cada overlay)
        if (range.romStart >= refLimit)
            for (const CodeRange& c : callers)
                for (size_t off = c.romStart; c.romStart != range.romStart && off + 4 <= (std::min)(rom.size(), c.romStart + c.bytes); off += 4) addRef(romWord(off));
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
                else if (op == 0x09 && hiSet[rs]) addRef(hiRegs[rs] + static_cast<uint32_t>(signExt(insn)), true);
                else if (op == 0x0D && hiSet[rs]) addRef(hiRegs[rs] + (insn & 0xFFFFu), true);
            }
        }

        // La candidata debe venir justo despues de un retorno (admitiendo relleno de ceros)
        // (o un `j` / `b` hacia atras: el cuerpo de un hilo no retorna, acaba en su bucle)
        auto endsFunction = [&](uint32_t w) { return w == kJrRa || (w >> 26) == 0x02u || ((w >> 16) == 0x1000u && (w & 0x8000u) != 0); };
        auto afterReturn = [&](uint32_t p) {
            uint32_t a = p - 4;
            while (a >= lo + 4 && word(a) == 0 && !endsFunction(word(a - 4))) a -= 4;
            return a >= lo + 4 && endsFunction(word(a - 4));
        };

        // Destinos de JAL desde cualquier seccion de codigo
        // crossCalls: llamadas desde otra seccion. libultra puede estar en el principal o en un bloque comprimido
        std::set<uint32_t> calls, crossCalls;
        for (const CodeRange& c : callers)
        {
            for (uint32_t a = c.vramStart; a + 4 <= c.textEnd; a += 4)
            {
                const uint32_t insn = romWord(c.romStart + (a - c.vramStart));
                // Un `j` que llega desde otra seccion es un salto de cola: su destino es una funcion de esta
                if ((insn >> 26) != 0x03 && ((insn >> 26) != 0x02 || c.romStart == range.romStart)) continue;
                const uint32_t target = jumpTarget(a, insn);
                if (target < lo || target >= hi) continue;
                calls.insert(target);
                if (c.romStart != range.romStart) crossCalls.insert(target);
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

        // Excepcion: codigo del juego que solo consulta contadores o estado del RCP (el hilo planificador de Donkey
        // Kong 64). Con marco de pila, sin cop0 / cache y sin escribir en ningun registro `lui 0xA4xx`
        auto onlyReadsHardware = [&](uint32_t from, uint32_t to) {
            uint32_t bases = 0;  // registros que apuntan al RCP
            bool framed = false;
            for (uint32_t a = from; a < to; a += 4)
            {
                const uint32_t insn = word(a), op = insn >> 26, rs = (insn >> 21) & 0x1Fu, rt = (insn >> 16) & 0x1Fu;
                if (op == 0x10 || op == 0x2F) return false;
                if (a < from + 64 && (insn >> 16) == 0x27BDu && (insn & 0x8000u) != 0) framed = true;
                if (op == 0x0F) bases = (insn & 0xFF00u) == 0xA400u ? bases | (1u << rt) : bases & ~(1u << rt);
                else if ((op == 0x09 || op == 0x0D) && (bases & (1u << rs))) bases |= 1u << rt;
                else if (op >= 0x28 && op <= 0x2E && (bases & (1u << rs))) return false;
            }
            return framed;
        };

        // Fin de una funcion a la que solo apunta un puntero, siguiendo tambien sus `j` internos (el compilador de
        // Electronic Arts los usa como `b`). 0 si algo no es una instruccion o no acaba
        auto linkedEnd = [&](uint32_t start) -> uint32_t {
            uint32_t farthest = start, target = 0;
            for (uint32_t a = start; a + 8 <= hi && a < start + 0x1000u; a += 4)
            {
                const uint32_t insn = word(a), op = insn >> 26;
                if (!isValidInstruction(insn)) return 0;
                if (branchTarget(insn, a, target))
                {
                    if (target < start || target >= start + 0x1000u) return 0;
                    farthest = (std::max)(farthest, target);
                }
                if (op == 0x02)
                {
                    target = jumpTarget(a, insn);
                    if (target > a && target < start + 0x1000u) farthest = (std::max)(farthest, target);
                    else if (a >= farthest) return a + 8;
                }
                if (insn == kJrRa && a >= farthest) return a + 8;
            }
            return 0;
        };

        std::set<uint32_t> candidates(calls);
        candidates.insert(refs.begin(), refs.end());
        uint32_t lastEnd = lo;
        for (uint32_t p : candidates)
        {
            // Un destino que empieza por `syscall` no es una funcion: Banjo-Tooie salta a una tabla de ellos y su
            // manejador de excepciones carga el overlay. La llamada se resuelve en ejecucion
            // Un `nop` de alineacion seguido del prologo es parte de la funcion si la llaman ahi mismo (el descompresor RNC de
            // A Bug's Life: sin simbolo quedaba como rutina vacia y las texturas de los personajes seguian comprimidas)
            const bool padded = word(p) == 0 && calls.count(p) != 0 && p + 8 <= hi && (word(p + 4) >> 16) == 0x27BDu && (word(p + 4) & 0x8000u) != 0;
            if (known.count(p) || (word(p) == 0 && !padded) || (word(p) & 0xFC00003Fu) == 0x0000000Cu) continue;
            // Ni el hueco de retardo de un `jr ra`: es el final de la funcion anterior
            if (p >= lo + 4 && word(p - 4) == kJrRa) continue;
            const bool called = calls.count(p) != 0;
            // Un puntero solo es creible si cae fuera de lo conocido y justo despues de un retorno
            if (!called && (p < lastEnd || covered[(p - lo) / 4] || !afterReturn(p))) continue;
            // En un programa enlazado de una vez un puntero justo detras de un retorno es una funcion, aunque no tenga
            // marco al principio y salte o llame por dentro (las tablas de rutinas del motor de World Cup 98)
            if (linked && !called)
                if (const uint32_t end = linkedEnd(p); end && !touchesHardware(p, end))
                {
                    found.push_back({ p, end - p });
                    lastEnd = end;
                    continue;
                }
            const uint32_t end = functionEnd(p);
            // Una de hardware llamada desde fuera de su seccion (o desde un bloque comprimido) debe figurar igualmente: sin su simbolo N64Recomp descarta
            // a quien la llama (la propia funcion tampoco se recompila y el exportador le pone su stub)
            if (end == 0 || end > hi || (touchesHardware(p, end) && !crossCalls.count(p) && !(ownBytes && range.romStart >= refLimit && called) &&
                                         !(!called && onlyReadsHardware(p, end)))) continue;

            // Marco de pila al principio: IDO puede adelantar instrucciones (p. ej. `lui`) al `addiu sp, sp, -N`
            bool hasFrame = false;
            for (uint32_t a = p, t = 0; a < end && a < p + 64 && !hasFrame; a += 4)
            {
                const uint32_t insn = word(a), op = insn >> 26;
                if (branchTarget(insn, a, t) || op == 0x02 || op == 0x03 || (op == 0 && ((insn & 0x3Fu) == 0x08 || (insn & 0x3Fu) == 0x09))) break;
                hasFrame = (insn >> 16) == 0x27BDu && (insn & 0x8000u) != 0;
            }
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

    // Primera pasada de una seccion superpuesta: cada prologo o destino JAL propio hasta su primer `jr ra`
    std::map<uint32_t, uint32_t> prologueFunctions(const std::vector<uint8_t>& rom, const CodeRange& range)
    {
        auto word = [&](uint32_t vram) {
            const size_t off = range.romStart + (vram - range.vramStart);
            return (static_cast<uint32_t>(rom[off]) << 24) | (static_cast<uint32_t>(rom[off + 1]) << 16) |
                   (static_cast<uint32_t>(rom[off + 2]) << 8) | static_cast<uint32_t>(rom[off + 3]);
        };
        const uint32_t lo = range.vramStart, hi = range.textEnd;
        std::set<uint32_t> entries{ lo }, called;
        for (uint32_t a = lo; a + 4 <= hi; a += 4)
        {
            const uint32_t insn = word(a);
            if ((insn & 0xFFFF0000u) == 0x27BD0000u && (insn & 0x8000u) != 0) entries.insert(a);
            if ((insn >> 26) == 3u)
            {
                const uint32_t target = jumpTarget(a, insn);
                if (target >= lo && target < hi && (target == lo || word(target - 4) != 0x03E00008u)) { entries.insert(target); called.insert(target); }
            }
        }
        dropLatePrologues(entries, called, [&](uint32_t a) { return a + 4 <= hi ? word(a) : 0u; });
        std::map<uint32_t, uint32_t> result;
        for (auto it = entries.begin(); it != entries.end(); ++it)
        {
            const uint32_t start = *it;
            const uint32_t hard = std::next(it) != entries.end() ? *std::next(it) : hi;
            uint32_t end = hard;
            bool returned = false;
            for (uint32_t cur = start; cur + 4 <= hard; cur += 4)
                if (word(cur) == 0x03E00008u) { end = (std::min)(cur + 8, hard); returned = true; break; }
            // Un `addiu sp` que no es la primera instruccion parte la funcion en dos: seguir hasta su retorno
            for (uint32_t cur = hard; !returned && cur + 8 <= hi; cur += 4)
                if (word(cur) == 0x03E00008u) { end = cur + 8; returned = true; }
            if (end > start) result[start] = end - start;
        }
        return result;
    }

    // Funciones hoja a las que solo se llega por un puntero que no esta a la vista (tablas que el juego construye en
    // memoria): en un hueco, justo detras de un retorno, instrucciones validas sin llamadas ni saltos al exterior
    // hasta un `jr ra`. `covered`: comienzo -> tamano de las ya declaradas
    std::vector<std::pair<uint32_t, uint32_t>> gapLeafFunctions(const std::vector<uint8_t>& rom, const CodeRange& range,
                                                                const std::map<uint32_t, uint32_t>& covered)
    {
        std::vector<std::pair<uint32_t, uint32_t>> found;
        const uint32_t lo = range.vramStart, hi = range.textEnd;
        if (hi <= lo || range.romStart + (hi - lo) > rom.size()) return found;
        auto word = [&](uint32_t vram) {
            const size_t off = range.romStart + (vram - lo);
            return (static_cast<uint32_t>(rom[off]) << 24) | (static_cast<uint32_t>(rom[off + 1]) << 16) |
                   (static_cast<uint32_t>(rom[off + 2]) << 8) | static_cast<uint32_t>(rom[off + 3]);
        };
        uint32_t reach = lo;  // hasta donde llegan las declaradas
        auto next = covered.begin();
        for (uint32_t p = lo + 8; p + 8 <= hi; p += 4)
        {
            while (next != covered.end() && next->first <= p) { reach = (std::max)(reach, next->first + next->second); ++next; }
            if (p < reach || word(p) == 0) continue;
            uint32_t back = p - 4;
            while (back >= lo + 4 && word(back) == 0 && word(back - 4) != kJrRaWord) back -= 4;
            if (back < lo + 4 || word(back - 4) != kJrRaWord) continue;
            const uint32_t limit = (std::min)(hi, next != covered.end() ? next->first : hi);
            uint32_t farthest = p, end = 0;
            for (uint32_t a = p; a + 8 <= limit && a < p + 256; a += 4)
            {
                const uint32_t w = word(a), op = w >> 26, funct = w & 0x3Fu;
                if (!isValidInstruction(w) || op == 2 || op == 3 || op == 16 || op == 47 ||
                    (op == 0 && (funct == 9 || funct == 12 || funct == 13 || (funct == 8 && w != kJrRaWord))) ||
                    (op == 15 && (w & 0xFF00u) == 0xA400u)) break;
                if (op == 1 || (op >= 4 && op <= 7) || (op >= 20 && op <= 23) || (op == 17 && ((w >> 21) & 31u) == 8))
                {
                    const uint32_t to = a + 4 + static_cast<uint32_t>(static_cast<int32_t>(static_cast<int16_t>(w & 0xFFFFu)) * 4);
                    if (to < p || to >= limit) break;
                    farthest = (std::max)(farthest, to);
                }
                if (w == kJrRaWord && a >= farthest) { end = a + 8; break; }
            }
            if (!end) continue;
            found.push_back({ p, end - p });
            reach = end;
        }
        return found;
    }

    // GCC (Paper Mario) deja casos de un `switch` despues del `jr ra`: la funcion se cortaba ahi, N64Recomp truncaba la
    // tabla de saltos en el primer destino de fuera y el `switch` acababa en switch_error. Devuelve el tamano que cubre
    // los destinos de las tablas de la funcion (`sltiu idx, N` + `lui` / `lw` + `jr`), o el mismo si no hay que alargarla
    uint32_t sizeWithJumpTables(const std::vector<uint8_t>& image, const CodeRange& range, uint32_t start, uint32_t size)
    {
        constexpr uint32_t kReach = 0x4000u;
        if (start < range.vramStart) return size;
        auto word = [&](uint32_t vram, uint32_t& out) {
            const size_t off = range.romStart + (vram - range.vramStart);
            if (vram < range.vramStart || (vram & 3u) || off + 4 > image.size()) return false;
            out = (static_cast<uint32_t>(image[off]) << 24) | (static_cast<uint32_t>(image[off + 1]) << 16) |
                  (static_cast<uint32_t>(image[off + 2]) << 8) | static_cast<uint32_t>(image[off + 3]);
            return true;
        };
        uint32_t end = start + size;
        for (uint32_t cur = start; cur < end; cur += 4)
        {
            uint32_t jr = 0;
            if (!word(cur, jr)) return size;
            const uint32_t target = (jr >> 21) & 31u;
            if ((jr >> 26) != 0 || (jr & 0x3Fu) != 0x08u || target == 31u) continue;
            // Hacia atras: `lw jr, lo(base)`, quiza `addu base, a, b`, y `lui` (+ `addiu`) sobre uno de ellos (GCC lo saca
            // fuera del bucle), ademas del `sltiu` con el numero de casos
            uint32_t count = 0, base = 32u, low = 0, table = 0, candidates = 0;
            uint32_t added[32] = {};
            for (uint32_t back = 4; back <= 128 && cur >= start + back; back += 4)
            {
                uint32_t w = 0;
                if (!word(cur - back, w)) break;
                const uint32_t op = w >> 26, rs = (w >> 21) & 31u, rt = (w >> 16) & 31u, rd = (w >> 11) & 31u;
                const uint32_t simm = static_cast<uint32_t>(static_cast<int32_t>(static_cast<int16_t>(w & 0xFFFFu)));
                if (base == 32u && op == 0x23u && rt == target) { base = rs; low = simm; candidates = 1u << rs; }
                else if (!table && candidates == (1u << (base & 31u)) && base != 32u && op == 0 && (w & 0x3Fu) == 0x21u && rd == base) candidates = (1u << rs) | (1u << rt);
                else if (!table && op == 0x09u && rs == rt && (candidates & (1u << rt))) added[rt] += simm;
                // `lui r; addiu s, r, lo`: la mitad alta queda en otro registro (Bass Hunter 64)
                else if (!table && op == 0x09u && rs != 0u && (candidates & (1u << rt))) { added[rs] = added[rt] + simm; candidates = 1u << rs; }
                else if (!table && op == 0x0Fu && (candidates & (1u << rt))) table = (w << 16) + added[rt] + low;
                else if (!count && op == 0x0Bu) count = w & 0xFFFFu;
                if (table && count) break;
            }
            if (!table || !count || count > 512u) continue;
            uint32_t farthest = 0;
            for (uint32_t i = 0; i < count; ++i)
            {
                uint32_t entry = 0;
                if (!word(table + i * 4u, entry) || entry < start || entry - start >= kReach || (entry & 3u)) { farthest = 0; break; }
                farthest = (std::max)(farthest, entry);
            }
            if (farthest < end) continue;
            // Hasta el primer `jr ra` que deja dentro los casos y todos los saltos condicionales
            uint32_t reach = farthest, found = 0;
            for (uint32_t at = start; at - start < kReach; at += 4)
            {
                uint32_t w = 0;
                if (!word(at, w)) break;
                const uint32_t op = w >> 26;
                if ((op >= 0x04 && op <= 0x07) || (op >= 0x14 && op <= 0x17) || op == 0x01 || (op == 0x11 && ((w >> 21) & 31u) == 8u))
                {
                    const uint32_t to = at + 4 + static_cast<uint32_t>(static_cast<int32_t>(static_cast<int16_t>(w & 0xFFFFu)) * 4);
                    if (to > reach && to - start < kReach) reach = to;
                }
                const bool jumpsBack = (w >> 16) == 0x1000u && (w & 0x8000u) != 0;
                if (at >= reach && (w == 0x03E00008u || jumpsBack || op == 0x02u)) { found = at + 8; break; }
            }
            if (found > end) end = found;
        }
        return end - start;
    }

    void writeFunctionEntry(std::ofstream& out, uint32_t vram, uint32_t size, uint32_t block = 0)
    {
        // 8 cifras tambien en las direcciones bajas: el exportador saca la direccion del nombre
        out << "    { name = \"func_" << std::hex << std::nouppercase << std::setw(8) << std::setfill('0') << vram << std::dec;
        if (block) out << "_c" << block;
        out << "\", vram = 0x" << std::hex << vram << ", size = 0x" << size << std::dec << " },\n";
    }
}

std::vector<std::pair<uint32_t, uint32_t>> RomAnalyzer::codeRanges() const
{
    std::vector<std::pair<uint32_t, uint32_t>> ranges;
    for (const CodeSection& s : sections_)
        if (s.recompile) ranges.push_back({ s.vram, s.textEnd });
    return ranges;
}

bool RomAnalyzer::exportToml(const std::string& outputPath, TaskProgress* task) const
{
    if (functions_.empty()) return false;
    std::ofstream out(outputPath, std::ios::trunc);
    if (!out.is_open()) return false;

    const uint32_t baseVram = mainVram();
    uint64_t sectionSize = (header_.size > 0x1000) ? ((header_.size - 0x1000) & ~3ull) : 0;
    const std::vector<uint8_t>& image = getRecompRom();

    // El principal termina, como funciones, donde empieza la primera seccion superpuesta por encima de el
    uint32_t mainLimit = 0xFFFFFFFFu;
    std::vector<CodeRange> code;
    for (size_t i = 0; i < sections_.size(); ++i)
    {
        const CodeSection& s = sections_[i];
        if (!s.recompile || s.overlay) continue;  // la direccion de un overlay reubicable no es real
        code.push_back({ s.vram, s.textEnd, s.rom, s.block ? s.size : 0u });
        // (lo que comparte direccion con el arranque minimo no recorta el principal)
        if (i > 0 && s.vram > baseVram && s.vram >= sections_.front().textEnd) mainLimit = (std::min)(mainLimit, s.vram);
    }
    // Con modulos USO el principal es solo el arranque: lo que le sigue en la ROM son los archivos de los modulos
    if (std::any_of(sections_.begin(), sections_.end(), [](const CodeSection& s) { return s.uso; }))
    {
        mainLimit = (std::min)(mainLimit, sections_.front().textEnd);
        sectionSize = (std::min)(sectionSize, static_cast<uint64_t>(mainLimit - baseVram));
    }
    // Con bloques comprimidos o secciones que comparten direccion el principal acaba donde empiezan: asi N64Recomp
    // ve las llamadas hacia ellos como llamadas a otra seccion (y, si comparten direccion, las resuelve en ejecucion)
    const bool suffixed = std::any_of(sections_.begin(), sections_.end(), [](const CodeSection& s) { return s.block != 0; });
    if (suffixed && mainLimit != 0xFFFFFFFFu)
        sectionSize = (std::min)(sectionSize, static_cast<uint64_t>(mainLimit - baseVram));

    out << "[[section]]\n";
    out << "rom = 0x1000\n";
    out << "vram = 0x" << std::hex << baseVram << std::dec << "\n";
    out << "size = 0x" << std::hex << sectionSize << std::dec << "\n";
    out << "name = \".text\"\n\n";
    out << "functions = [\n";

    // Los overlays reubicables llaman a funciones fijas por su direccion real: cuentan como llamadores de las demas
    std::vector<CodeRange> overlayCode;
    for (const CodeSection& s : sections_)
        if (s.overlay) overlayCode.push_back({ s.vram, s.textEnd, s.rom, s.size });

    // El primer escaneo recorre la ROM como si todo fuera del principal: lo que cae dentro del codigo de otra
    // seccion es ese mismo codigo con una direccion falsa (y sus tablas de saltos no cuadran)
    auto belongsElsewhere = [&](uint32_t vram) {
        if (sections_.empty() || vram < sections_.front().textEnd) return false;  // codigo del principal
        const uint64_t at = static_cast<uint64_t>(vram - baseVram) + 0x1000u;
        for (size_t i = 1; i < sections_.size(); ++i)
        {
            const CodeSection& s = sections_[i];
            if (s.rom < romData_.size() && at >= s.rom && at < static_cast<uint64_t>(s.rom) + (s.textEnd - s.vram)) return true;
        }
        return false;
    };

    std::map<uint32_t, uint32_t> known;
    for (const auto& func : functions_)
    {
        // Por debajo solo hay entry.s; con carga en 0x80000400 (6102 / 6103) bootproc esta justo despues
        if (func.vramAddress < ((baseVram & 0xF0000000u) | 0x450u) || func.vramAddress >= mainLimit || belongsElsewhere(func.vramAddress)) continue;
        const uint32_t size = code.empty() ? func.size : sizeWithJumpTables(image, code.front(), func.vramAddress, func.size);
        writeFunctionEntry(out, func.vramAddress, size);
        known[func.vramAddress] = size;
    }
    if (!code.empty())
    {
        std::vector<CodeRange> callers = code;
        callers.insert(callers.end(), overlayCode.begin(), overlayCode.end());
        std::map<uint32_t, uint32_t> declared = known;
        for (const auto& fn : findMissingFunctions(image, code.front(), callers, known))
            if (fn.first < mainLimit)
            {
                const uint32_t size = sizeWithJumpTables(image, code.front(), fn.first, fn.second);
                writeFunctionEntry(out, fn.first, size);
                declared[fn.first] = size;
            }
        for (const auto& fn : gapLeafFunctions(image, code.front(), declared))
            if (fn.first < mainLimit) writeFunctionEntry(out, fn.first, sizeWithJumpTables(image, code.front(), fn.first, fn.second));
    }
    out << "]\n";

    // Con el programa en direcciones bajas muchas funciones solo se llaman por puntero (tablas de datos, `lui`+`addiu`), con
    // direcciones virtuales o su equivalente KSEG0: el descubrimiento, hecho antes de bajarlas, no las reconoce
    std::set<uint32_t> lowPointers;
    if (lowProgram_)
    {
        auto add = [&](uint32_t value) {
            if (value >= 0x80000000u && value < 0x80800000u) value = lowProgram_ + (value - 0x80000000u);
            if (value >= 0x00100000u && value < 0x00800000u && !(value & 3u)) lowPointers.insert(value);
        };
        for (size_t i = 1; i < sections_.size(); ++i)
        {
            const CodeSection& s = sections_[i];
            if (s.vram >= 0x00800000u) continue;
            uint32_t high[32] = {};
            for (size_t at = s.rom; at + 4 <= static_cast<size_t>(s.rom) + s.size && at + 4 <= image.size(); at += 4)
            {
                const uint32_t w = (static_cast<uint32_t>(image[at]) << 24) | (static_cast<uint32_t>(image[at + 1]) << 16) |
                                   (static_cast<uint32_t>(image[at + 2]) << 8) | static_cast<uint32_t>(image[at + 3]);
                add(w);
                if ((w >> 26) == 0x03u) add((w & 0x03FFFFFFu) << 2);
                if ((w >> 26) == 0x0Fu) high[(w >> 16) & 31u] = w << 16;
                else if ((w >> 26) == 0x09u && high[(w >> 21) & 31u])
                    add(high[(w >> 21) & 31u] + static_cast<uint32_t>(static_cast<int32_t>(static_cast<int16_t>(w & 0xFFFFu))));
            }
        }
    }

    std::vector<LowFunction> lowFunctions;
    for (size_t i = 1; i < sections_.size(); ++i)
    {
        if (taskCancelled(task)) return false;
        taskAdvance(task, 0.2 + 0.8 * static_cast<double>(i) / static_cast<double>(sections_.size()));
        const CodeSection& s = sections_[i];
        if (!s.recompile || static_cast<size_t>(s.rom) + s.size > image.size()) continue;
        if (s.overlay)
        {
            out << "\n[[section]]\n" << "rom = 0x" << std::hex << s.rom << "\nvram = 0x" << s.vram << "\nsize = 0x" << s.size
                << "\nname = \"." << (s.uso ? "uso_" : "rel_") << s.rom << std::dec << "\"\n\nfunctions = [\n";
            for (const auto& fn : overlayFunctions(image, s))
                out << "    { name = \"func_" << std::hex << fn.first << std::dec << "_r" << s.overlay << "\", vram = 0x" << std::hex
                    << fn.first << ", size = 0x" << fn.second << std::dec << " },\n";
            out << "]\nrelocs = [\n";
            for (const SectionReloc& r : s.relocs)
            {
                const char* type = r.type == 4u ? "R_MIPS_26" : r.type == 5u ? "R_MIPS_HI16" : "R_MIPS_LO16";
                // Las de un modulo USO van como comentario: la seccion es reubicable, pero N64Recomp las deja como
                // instrucciones corrientes y el exportador pone en su lugar la lectura de lo que hay en memoria
                if (s.uso)
                    out << "    # type = \"" << type << "\", vram = 0x" << std::hex << r.vram << std::dec << (r.target ? "" : " externa") << "\n";
                else
                    out << "    { type = \"" << type << "\", vram = 0x" << std::hex << r.vram << ", target_vram = 0x" << r.target << std::dec << " },\n";
            }
            out << "]\n";
            continue;
        }
        out << "\n[[section]]\n" << "rom = 0x" << std::hex << s.rom << "\nvram = 0x" << s.vram << "\nsize = 0x" << s.size
            << "\nname = \".ovl_" << s.rom << std::dec << "\"\n\nfunctions = [\n";
        const CodeRange range{ s.vram, s.textEnd, s.rom };
        // Solo pueden llamar a esta seccion las que pueden estar cargadas a la vez: las que no la pisan
        std::vector<CodeRange> callers;
        for (const CodeRange& c : code)
            if (c.romStart == range.romStart || c.textEnd <= s.vram || c.vramStart >= s.vram + s.size) callers.push_back(c);
        callers.insert(callers.end(), overlayCode.begin(), overlayCode.end());
        const size_t refLimit = s.block && s.rom >= romData_.size() ? romData_.size() : SIZE_MAX;
        // Los prologos recuperan funciones a las que nadie llama, pero un `addiu sp` intermedio puede partir una
        // funcion: donde contradicen a una funcion referenciada manda la referencia
        std::map<uint32_t, uint32_t> prologues = prologueFunctions(image, range);
        for (const auto& fn : findMissingFunctions(image, range, callers, {}, refLimit, s.size))
        {
            const auto cut = prologues.find(fn.first);
            if (cut == prologues.end() || cut->second >= fn.second) continue;
            prologues.erase(prologues.lower_bound(fn.first), prologues.lower_bound(fn.first + fn.second));
        }
        // El comienzo de un bloque comprimido es una funcion aunque solo se la llame por puntero (arranque del modulo)
        if (s.block && prologues.empty())
        {
            const std::map<uint32_t, uint32_t> all = prologueFunctions(image, range);
            const auto first = all.find(s.vram);
            bool referenced = false;
            for (const auto& fn : findMissingFunctions(image, range, callers, {}, refLimit, s.size)) referenced = referenced || fn.first == s.vram;
            if (first != all.end() && !referenced) prologues.insert(*first);
        }
        std::map<uint32_t, uint32_t> declared;
        auto write = [&](uint32_t vram, uint32_t size) {
            declared[vram] = sizeWithJumpTables(image, range, vram, size);
            writeFunctionEntry(out, vram, declared[vram], s.block);
            if (lowProgram_ && vram < 0x00800000u)
            {
                std::ostringstream name;
                name << "func_" << std::hex << std::setw(8) << std::setfill('0') << vram << std::dec;
                if (s.block) name << "_c" << s.block;
                lowFunctions.push_back({ i, vram, declared[vram], name.str() });
            }
        };
        for (const auto& fn : prologues) write(fn.first, fn.second);
        for (const auto& fn : findMissingFunctions(image, range, callers, prologues, refLimit, s.size, s.linked)) write(fn.first, fn.second);
        for (const auto& fn : gapLeafFunctions(image, range, declared)) write(fn.first, fn.second);
        if (lowProgram_ && s.vram < 0x00800000u)
        {
            auto word = [&](uint32_t at) {
                const size_t off = s.rom + (at - s.vram);
                return (static_cast<uint32_t>(image[off]) << 24) | (static_cast<uint32_t>(image[off + 1]) << 16) |
                       (static_cast<uint32_t>(image[off + 2]) << 8) | static_cast<uint32_t>(image[off + 3]);
            };
            constexpr uint32_t kJrRa = 0x03E00008u;
            // Y los comienzos a los que no apunta nadie: detras de un `jr $ra`, su hueco y el relleno
            std::set<uint32_t> candidates(lowPointers.lower_bound(s.vram), lowPointers.lower_bound(s.textEnd));
            for (uint32_t at = s.vram; at + 12u <= s.textEnd; at += 4u)
            {
                if (word(at) != kJrRa) continue;
                uint32_t next = at + 8u;
                while (next + 4u < s.textEnd && word(next) == 0u) next += 4u;
                const uint32_t first = word(next), op = first >> 26;
                if (first == kJrRa || (first >> 16) == 0x27BDu || op == 0x0Fu || op == 0x23u) candidates.insert(next);
                else if (next + 8u < s.textEnd && ((word(next + 4u) >> 26) == 0x0Fu || word(next + 4u) == kJrRa))
                    candidates.insert(next + 4u);  // tras una palabra suelta
            }
            for (const uint32_t vram : candidates)
            {
                if (declared.count(vram)) continue;
                // Solo donde empieza codigo (detras de otra funcion, o con un marco de pila, un retorno o un argumento que se
                // guarda) y no dentro de una funcion larga: las entradas de sus tablas de saltos tambien son punteros
                const uint32_t first = word(vram);
                uint32_t back = vram;
                while (back > s.vram && word(back - 4u) == 0u) back -= 4u;
                bool boundary = first == kJrRa || ((first >> 16) == 0x27BDu && (first & 0x8000u)) || (first >> 18) == (0xAFA4u >> 2);
                for (uint32_t n = 4u; n <= 16u && !boundary && back >= s.vram + n; n += 4u)
                    boundary = word(back - n) == kJrRa || (word(back - n) >> 26) == 2u;
                if (!boundary) continue;
                const auto after = declared.upper_bound(vram);
                if (after != declared.begin())
                {
                    const auto before = std::prev(after);
                    if (before->first + before->second > vram && before->second > 0x20u) continue;
                }
                // Hasta el primer retorno o salto fuera que dejan dentro todos los saltos condicionales
                uint32_t farthest = vram, end = 0;
                for (uint32_t at = vram; at + 8u <= s.textEnd && at - vram < 0x4000u; at += 4u)
                {
                    const uint32_t w = word(at), op = w >> 26;
                    if (op == 1u || (op >= 4u && op <= 7u) || (op >= 20u && op <= 23u) || (op == 17u && ((w >> 21) & 31u) == 8u))
                        farthest = (std::max)(farthest, at + 4u + static_cast<uint32_t>(static_cast<int32_t>(static_cast<int16_t>(w & 0xFFFFu)) * 4));
                    else if ((w == kJrRa || op == 2u) && at + 4u >= farthest) { end = at + 8u; break; }
                }
                if (end) write(vram, end - vram);
            }
        }
        out << "]\n";
    }
    out.close();
    locateLowTables(lowFunctions);  // lo ultimo: puede agrandar la imagen que se ha estado leyendo
    return true;
}

// Tablas de saltos de un programa en direcciones bajas. N64Recomp las busca en la imagen a la misma distancia de la
// funcion que en memoria, asi que no encuentra las que se leen por KSEG0 (el programa esta en la RAM 0: 0x80038788 es la
// virtual 0x00138788) ni las que estan en los datos de otro modulo. A las primeras se les cambia el `lui` por el de la
// direccion virtual (la misma memoria) y de todas se copian las entradas donde las busca
void RomAnalyzer::locateLowTables(const std::vector<LowFunction>& functions) const
{
    tablePatches_.clear();
    if (!lowProgram_ || recompRom_.empty()) return;
    auto wordAt = [&](size_t off) {
        return (static_cast<uint32_t>(recompRom_[off]) << 24) | (static_cast<uint32_t>(recompRom_[off + 1]) << 16) |
               (static_cast<uint32_t>(recompRom_[off + 2]) << 8) | static_cast<uint32_t>(recompRom_[off + 3]);
    };
    auto sectionAt = [&](uint32_t vram) -> const CodeSection* {
        for (size_t i = 1; i < sections_.size(); ++i)
        {
            const CodeSection& s = sections_[i];
            if (!s.overlay && vram >= s.vram && vram < s.vram + s.size) return &s;
        }
        return nullptr;
    };
    auto overCode = [&](uint64_t from, uint64_t to) {
        for (const CodeSection& s : sections_)
        {
            const uint64_t start = s.rom, end = start + (s.textEnd - s.vram);
            if (from < end && to > start) return true;
        }
        return false;
    };
    std::vector<std::pair<size_t, std::vector<uint32_t>>> copies;  // posicion en la imagen y palabras
    for (const LowFunction& f : functions)
    {
        const CodeSection& s = sections_[f.section];
        const size_t start = s.rom + (f.vram - s.vram);
        if (start + f.size > recompRom_.size()) continue;
        struct Value { uint32_t value = 0; size_t lui = 0; bool known = false; } regs[32];
        std::set<size_t> patched;
        for (uint32_t off = 0; off + 4 <= f.size; off += 4)
        {
            const uint32_t w = wordAt(start + off), op = w >> 26, rs = (w >> 21) & 31u, rt = (w >> 16) & 31u, rd = (w >> 11) & 31u;
            const uint32_t simm = static_cast<uint32_t>(static_cast<int32_t>(static_cast<int16_t>(w & 0xFFFFu)));
            if (op == 0x0Fu) { regs[rt] = { w << 16, start + off, true }; continue; }
            if (op == 0x09u) { if (regs[rs].known) regs[rt] = { regs[rs].value + simm, regs[rs].lui, true }; else regs[rt].known = false; continue; }
            if (op == 0u && (w & 0x3Fu) == 0x21u)
            {
                // constante + indice: se conserva la constante
                const Value kept = regs[rs].known ? regs[rs] : regs[rt];
                regs[rd] = kept;
                continue;
            }
            if (op == 0x23u && regs[rs].known)
            {
                const uint32_t table = regs[rs].value + simm;
                const size_t lui = regs[rs].lui;
                regs[rt].known = false;
                bool jumps = false;
                for (uint32_t k = off + 4; k <= off + 12 && k + 4 <= f.size && !jumps; k += 4)
                {
                    const uint32_t next = wordAt(start + k);
                    jumps = (next >> 26) == 0u && (next & 0x3Fu) == 0x08u && ((next >> 21) & 31u) == rt;
                }
                if (!jumps) continue;
                const uint32_t virt = table >= 0x80000000u ? lowProgram_ + (table - 0x80000000u) : table;
                const CodeSection* holder = sectionAt(virt);
                if (!holder) continue;
                std::vector<uint32_t> entries;
                for (size_t at = holder->rom + (virt - holder->vram); at + 4 <= recompRom_.size() && entries.size() < 512; at += 4)
                {
                    const uint32_t entry = wordAt(at);
                    if (entry < f.vram || entry >= f.vram + f.size || (entry & 3u)) break;
                    entries.push_back(entry);
                }
                if (entries.empty()) continue;
                if (table >= 0x80000000u && patched.insert(lui).second)
                {
                    const uint32_t insn = wordAt(lui);
                    const uint32_t high = (insn & 0xFFFFu) - 0x8000u + (lowProgram_ >> 16);
                    char patch[160];
                    std::snprintf(patch, sizeof(patch), "\n[[patches.instruction]]\nfunc = \"%s\"\nvram = 0x%08X\nvalue = 0x%08X\n",
                                  f.name.c_str(), f.vram + static_cast<uint32_t>(lui - start), (insn & 0xFFFF0000u) | (high & 0xFFFFu));
                    tablePatches_[f.name] += patch;
                }
                const int64_t dest = static_cast<int64_t>(s.rom) + static_cast<int64_t>(virt) - static_cast<int64_t>(s.vram);
                if (dest < 0x1000 || dest == static_cast<int64_t>(holder->rom + (virt - holder->vram))) continue;
                entries.push_back(0);  // fin de la tabla
                if (!overCode(static_cast<uint64_t>(dest), static_cast<uint64_t>(dest) + entries.size() * 4u))
                    copies.emplace_back(static_cast<size_t>(dest), std::move(entries));
                continue;
            }
            // Cualquier otra escritura en un registro deja de ser una constante conocida
            if (op == 0u) regs[rd].known = false;
            else if (op == 0x08u || (op >= 0x0Au && op <= 0x0Eu) || (op >= 0x20u && op <= 0x27u) || op == 0x37u) regs[rt].known = false;
        }
    }
    for (const auto& [at, words] : copies)
    {
        if (at + words.size() * 4u > recompRom_.size()) recompRom_.resize((at + words.size() * 4u + 15u) & ~static_cast<size_t>(15), 0);
        for (size_t i = 0; i < words.size(); ++i)
            for (int b = 0; b < 4; ++b) recompRom_[at + i * 4u + b] = static_cast<uint8_t>(words[i] >> (24 - 8 * b));
    }
}
