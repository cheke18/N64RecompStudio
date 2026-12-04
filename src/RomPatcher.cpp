#include "RomPatcher.h"
#include "TaskProgress.h"
#include "../templates/android_ndk/app/src/main/cpp/gameshark.h"

#include <algorithm>
#include <cstring>
#include <fstream>
#include <iterator>
#include <system_error>
#include <tuple>

namespace
{
    constexpr size_t kMaxRom = 128u * 1024u * 1024u;  // limite de cordura para tamanos declarados por un parche

    uint32_t crc32Of(const uint8_t* data, size_t size)
    {
        static uint32_t table[256];
        static const bool ready = [] {
            for (uint32_t i = 0; i < 256; ++i)
            {
                uint32_t c = i;
                for (int bit = 0; bit < 8; ++bit) c = (c & 1u) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
                table[i] = c;
            }
            return true;
        }();
        (void)ready;
        uint32_t crc = 0xFFFFFFFFu;
        for (size_t i = 0; i < size; ++i) crc = table[(crc ^ data[i]) & 0xFFu] ^ (crc >> 8);
        return crc ^ 0xFFFFFFFFu;
    }

    uint32_t adler32Of(const uint8_t* data, size_t size)
    {
        uint32_t a = 1, b = 0;
        for (size_t i = 0; i < size;)
        {
            const size_t stop = (std::min)(size, i + 5000);
            for (; i < stop; ++i) { a += data[i]; b += a; }
            a %= 65521u;
            b %= 65521u;
        }
        return (b << 16) | a;
    }

    // Orden de bytes alternativo: 1 = .v64 (parejas cambiadas), 2 = .n64 (palabras invertidas). Es su propia inversa
    std::vector<uint8_t> reorder(const std::vector<uint8_t>& data, int order)
    {
        std::vector<uint8_t> out(data);
        const size_t step = order == 1 ? 2 : 4;
        for (size_t i = 0; order != 0 && i + step <= out.size(); i += step)
            std::reverse(out.begin() + i, out.begin() + i + step);
        return out;
    }

    // ---- IPS --------------------------------------------------------------------------------
    bool applyIps(const std::vector<uint8_t>& source, const std::vector<uint8_t>& patch, std::vector<uint8_t>& target, std::string& error)
    {
        target = source;
        size_t at = 5;
        while (at + 3 <= patch.size())
        {
            if (std::memcmp(patch.data() + at, "EOF", 3) == 0)
            {
                at += 3;
                if (at + 3 == patch.size())  // extension de recorte
                {
                    const size_t length = (static_cast<size_t>(patch[at]) << 16) | (patch[at + 1] << 8) | patch[at + 2];
                    if (length < target.size()) target.resize(length);
                }
                return true;
            }
            const size_t offset = (static_cast<size_t>(patch[at]) << 16) | (patch[at + 1] << 8) | patch[at + 2];
            at += 3;
            if (at + 2 > patch.size()) break;
            size_t length = (static_cast<size_t>(patch[at]) << 8) | patch[at + 1];
            at += 2;
            const bool repeated = length == 0;
            if (repeated)
            {
                if (at + 3 > patch.size()) break;
                length = (static_cast<size_t>(patch[at]) << 8) | patch[at + 1];
                at += 2;
            }
            else if (at + length > patch.size()) break;
            if (offset + length > target.size()) target.resize(offset + length, 0);
            if (repeated) std::fill_n(target.begin() + offset, length, patch[at++]);
            else { std::copy_n(patch.begin() + at, length, target.begin() + offset); at += length; }
        }
        error = "parche IPS truncado (falta la marca EOF)";
        return false;
    }

    // ---- BPS --------------------------------------------------------------------------------
    bool bpsNumber(const std::vector<uint8_t>& patch, size_t& at, size_t end, uint64_t& value)
    {
        value = 0;
        uint64_t scale = 1;
        for (int bytes = 0; bytes < 10 && at < end; ++bytes)
        {
            const uint8_t x = patch[at++];
            value += static_cast<uint64_t>(x & 0x7Fu) * scale;
            if (x & 0x80u) return true;
            scale <<= 7;
            value += scale;
        }
        return false;
    }

    uint32_t little32(const uint8_t* p) { return p[0] | (p[1] << 8) | (p[2] << 16) | (static_cast<uint32_t>(p[3]) << 24); }

    bool applyBps(const std::vector<uint8_t>& source, const std::vector<uint8_t>& patch, std::vector<uint8_t>& target,
                  std::string& notes, std::string& error)
    {
        if (patch.size() < 4 + 12) { error = "parche BPS truncado"; return false; }
        const size_t end = patch.size() - 12;
        if (crc32Of(patch.data(), patch.size() - 4) != little32(patch.data() + patch.size() - 4))
        { error = "el parche BPS está dañado (CRC32 propio incorrecto)"; return false; }
        const uint32_t sourceCrc = little32(patch.data() + end), targetCrc = little32(patch.data() + end + 4);
        size_t at = 4;
        uint64_t sourceSize = 0, targetSize = 0, metadata = 0;
        if (!bpsNumber(patch, at, end, sourceSize) || !bpsNumber(patch, at, end, targetSize) || !bpsNumber(patch, at, end, metadata) ||
            targetSize > kMaxRom || metadata > end - at)
        { error = "cabecera BPS no válida"; return false; }
        at += static_cast<size_t>(metadata);
        std::vector<uint8_t> input;
        int order = -1;
        for (int candidate = 0; candidate < 3 && order < 0; ++candidate)
        {
            input = reorder(source, candidate);
            if (input.size() == sourceSize && crc32Of(input.data(), input.size()) == sourceCrc) order = candidate;
        }
        if (order < 0)
        {
            error = "esta ROM no es la que espera el parche BPS (tamaño o CRC32 distintos: otra región o revisión)";
            return false;
        }
        if (order) notes = "el parche esperaba la ROM en otro orden de bytes; se ha convertido";
        std::vector<uint8_t> out;
        out.reserve(static_cast<size_t>(targetSize));
        int64_t sourceAt = 0, targetAt = 0;
        while (at < end)
        {
            uint64_t data = 0;
            if (!bpsNumber(patch, at, end, data)) break;
            const unsigned action = data & 3u;
            const uint64_t length = (data >> 2) + 1;
            if (length > targetSize - out.size()) { error = "parche BPS no válido (escribe fuera de la ROM)"; return false; }
            if (action == 0)
            {
                if (out.size() + length > input.size()) { error = "parche BPS no válido (lee fuera de la ROM)"; return false; }
                out.insert(out.end(), input.begin() + out.size(), input.begin() + static_cast<size_t>(out.size() + length));
            }
            else if (action == 1)
            {
                if (length > end - at) { error = "parche BPS truncado"; return false; }
                out.insert(out.end(), patch.begin() + at, patch.begin() + static_cast<size_t>(at + length));
                at += static_cast<size_t>(length);
            }
            else
            {
                uint64_t raw = 0;
                if (!bpsNumber(patch, at, end, raw)) { error = "parche BPS truncado"; return false; }
                const int64_t shift = (raw & 1u) ? -static_cast<int64_t>(raw >> 1) : static_cast<int64_t>(raw >> 1);
                if (action == 2)
                {
                    sourceAt += shift;
                    if (sourceAt < 0 || static_cast<uint64_t>(sourceAt) + length > input.size())
                    { error = "parche BPS no válido (copia fuera de la ROM)"; return false; }
                    out.insert(out.end(), input.begin() + static_cast<size_t>(sourceAt), input.begin() + static_cast<size_t>(sourceAt + length));
                    sourceAt += static_cast<int64_t>(length);
                }
                else
                {
                    targetAt += shift;
                    if (targetAt < 0 || static_cast<uint64_t>(targetAt) >= out.size())
                    { error = "parche BPS no válido (copia adelantada)"; return false; }
                    for (uint64_t i = 0; i < length; ++i) out.push_back(out[static_cast<size_t>(targetAt++)]);  // puede solaparse
                }
            }
        }
        if (out.size() != targetSize || crc32Of(out.data(), out.size()) != targetCrc)
        { error = "el resultado del parche BPS no coincide con su CRC32"; return false; }
        target = reorder(out, order);
        return true;
    }

    // ---- xdelta (VCDIFF, RFC 3284) -----------------------------------------------------------
    struct Reader
    {
        const uint8_t* at;
        const uint8_t* end;
        bool ok = true;
        uint8_t byte()
        {
            if (at >= end) { ok = false; return 0; }
            return *at++;
        }
        uint64_t number()
        {
            uint64_t value = 0;
            for (int i = 0; i < 9; ++i)
            {
                const uint8_t x = byte();
                value = (value << 7) | (x & 0x7Fu);
                if (!(x & 0x80u)) return value;
            }
            ok = false;
            return 0;
        }
        Reader section(uint64_t length)
        {
            if (length > static_cast<uint64_t>(end - at)) { ok = false; return { end, end, false }; }
            const Reader part{ at, at + length, true };
            at += length;
            return part;
        }
    };

    enum : uint8_t { kNoop, kAdd, kRun, kCopy };
    struct Instruction { uint8_t type = kNoop, size = 0, mode = 0; };
    struct Code { Instruction first, second; };

    // Tabla de codigos por defecto de la norma
    std::vector<Code> defaultCodes()
    {
        std::vector<Code> codes;
        codes.push_back({ { kRun, 0, 0 }, {} });
        for (int size = 0; size <= 17; ++size) codes.push_back({ { kAdd, static_cast<uint8_t>(size), 0 }, {} });
        for (uint8_t mode = 0; mode < 9; ++mode)
        {
            codes.push_back({ { kCopy, 0, mode }, {} });
            for (int size = 4; size <= 18; ++size) codes.push_back({ { kCopy, static_cast<uint8_t>(size), mode }, {} });
        }
        for (uint8_t mode = 0; mode < 9; ++mode)
            for (int add = 1; add <= 4; ++add)
                for (int copy = 4; copy <= (mode < 6 ? 6 : 4); ++copy)
                    codes.push_back({ { kAdd, static_cast<uint8_t>(add), 0 }, { kCopy, static_cast<uint8_t>(copy), mode } });
        for (uint8_t mode = 0; mode < 9; ++mode) codes.push_back({ { kCopy, 4, mode }, { kAdd, 1, 0 } });
        return codes;
    }

    bool applyVcdiff(const std::vector<uint8_t>& source, const std::vector<uint8_t>& patch, std::vector<uint8_t>& target,
                     std::string& error, bool& wrongSource)
    {
        static const std::vector<Code> codes = defaultCodes();
        wrongSource = false;
        Reader in{ patch.data() + 4, patch.data() + patch.size() };
        const uint8_t header = in.byte();
        if (header & 1u) in.byte();  // compresor secundario declarado: solo importa si alguna ventana lo usa
        if (header & 2u) { error = "el parche xdelta usa una tabla de códigos propia, no admitida"; return false; }
        if (header & 4u) in.section(in.number());  // cabecera de aplicacion (nombres de archivo)
        std::vector<uint8_t> out;
        while (in.ok && in.at < in.end)
        {
            const uint8_t window = in.byte();
            uint64_t segmentLength = 0, segmentAt = 0;
            if (window & 3u) { segmentLength = in.number(); segmentAt = in.number(); }
            Reader body = in.section(in.number());
            const uint64_t targetLength = body.number();
            const uint8_t compressed = body.byte();
            if (compressed)
            {
                error = "el parche xdelta esta comprimido por dentro (djw, fgk o lzma), no admitido; "
                        "se puede rehacer con xdelta3 -S none";
                return false;
            }
            const uint64_t dataLength = body.number(), instructionLength = body.number(), addressLength = body.number();
            uint32_t checksum = 0;
            if (window & 4u) for (int i = 0; i < 4; ++i) checksum = (checksum << 8) | body.byte();
            Reader data = body.section(dataLength), instructions = body.section(instructionLength), addresses = body.section(addressLength);
            if (!in.ok || !body.ok || targetLength > kMaxRom || out.size() + targetLength > kMaxRom)
            { error = "parche xdelta truncado o no válido"; return false; }
            const std::vector<uint8_t>& origin = (window & 2u) ? out : source;
            if ((window & 3u) && (segmentAt > origin.size() || segmentLength > origin.size() - segmentAt))
            {
                wrongSource = true;
                error = "esta ROM es más corta de lo que espera el parche xdelta (otra región o revisión)";
                return false;
            }
            const std::vector<uint8_t> segment((window & 3u) ? origin.begin() + static_cast<size_t>(segmentAt) : origin.begin(),
                                               (window & 3u) ? origin.begin() + static_cast<size_t>(segmentAt + segmentLength) : origin.begin());
            std::vector<uint8_t> piece;
            piece.reserve(static_cast<size_t>(targetLength));
            uint64_t near_[4] = {};
            std::vector<uint64_t> same(3 * 256, 0);
            unsigned nextNear = 0;
            while (instructions.ok && instructions.at < instructions.end)
            {
                const Code& code = codes[instructions.byte()];
                for (const Instruction* step : { &code.first, &code.second })
                {
                    if (step->type == kNoop) continue;
                    const uint64_t size = step->size ? step->size : instructions.number();
                    if (size > targetLength - piece.size()) { error = "parche xdelta no válido (ventana desbordada)"; return false; }
                    if (step->type == kAdd)
                    {
                        const Reader bytes = data.section(size);
                        if (!data.ok) { error = "parche xdelta truncado"; return false; }
                        piece.insert(piece.end(), bytes.at, bytes.end);
                    }
                    else if (step->type == kRun) piece.insert(piece.end(), static_cast<size_t>(size), data.byte());
                    else
                    {
                        const uint64_t here = segment.size() + piece.size();
                        uint64_t address;
                        if (step->mode == 0) address = addresses.number();
                        else if (step->mode == 1) address = here - addresses.number();
                        else if (step->mode < 6) address = near_[step->mode - 2] + addresses.number();
                        else address = same[(step->mode - 6) * 256 + addresses.byte()];
                        if (!addresses.ok || address >= here) { error = "parche xdelta no válido (dirección de copia)"; return false; }
                        near_[nextNear] = address;
                        nextNear = (nextNear + 1) % 4;
                        same[address % same.size()] = address;
                        for (uint64_t i = 0; i < size; ++i, ++address)
                            piece.push_back(address < segment.size() ? segment[static_cast<size_t>(address)]
                                                                     : piece[static_cast<size_t>(address - segment.size())]);
                    }
                }
            }
            if (!data.ok || piece.size() != targetLength) { error = "parche xdelta truncado o no válido"; return false; }
            if ((window & 4u) && adler32Of(piece.data(), piece.size()) != checksum)
            {
                wrongSource = true;
                error = "esta ROM no es la que espera el parche xdelta (suma de control distinta: otra región o revisión)";
                return false;
            }
            out.insert(out.end(), piece.begin(), piece.end());
        }
        if (!in.ok) { error = "parche xdelta truncado"; return false; }
        target = std::move(out);
        return true;
    }

    std::string utf8(const std::filesystem::path& path)
    {
        const std::u8string text = path.u8string();
        return std::string(text.begin(), text.end());
    }

    std::filesystem::path fromUtf8(const std::string& text)
    {
        return std::filesystem::path(std::u8string(text.begin(), text.end()));
    }
}

bool applyRomPatch(const std::vector<uint8_t>& source, const std::vector<uint8_t>& patch, std::vector<uint8_t>& target,
                   std::string& notes, std::string& error)
{
    notes.clear();
    error.clear();
    if (source.size() < 0x1000) { error = "la ROM de origen no es válida"; return false; }
    if (patch.size() >= 8 && std::memcmp(patch.data(), "PATCH", 5) == 0) return applyIps(source, patch, target, error);
    if (patch.size() >= 4 && std::memcmp(patch.data(), "BPS1", 4) == 0) return applyBps(source, patch, target, notes, error);
    if (patch.size() >= 5 && patch[0] == 0xD6 && patch[1] == 0xC3 && patch[2] == 0xC4)
    {
        std::string first;
        for (int order = 0; order < 3; ++order)
        {
            bool wrongSource = false;
            std::vector<uint8_t> out;
            if (applyVcdiff(reorder(source, order), patch, out, error, wrongSource))
            {
                if (order) notes = "el parche esperaba la ROM en otro orden de bytes; se ha convertido";
                target = reorder(out, order);
                return true;
            }
            if (!order) first = error;
            if (!wrongSource) break;
        }
        error = first;
        return false;
    }
    error = "formato de parche no reconocido (se admiten IPS, BPS y xdelta)";
    return false;
}

std::filesystem::path findModsRoot(const std::filesystem::path& start)
{
    std::error_code ec;
    std::filesystem::path dir = std::filesystem::absolute(start, ec);
    for (int up = 0; up < 6 && !dir.empty(); ++up)
    {
        if (std::filesystem::is_directory(dir / "mods", ec)) return dir / "mods";
        if (dir == dir.parent_path()) break;
        dir = dir.parent_path();
    }
    return {};
}

namespace
{
    // Los mismos archivos y el mismo lector que usa el menu de trucos del APK
    void readCheats(const std::filesystem::path& file, uint32_t crc1, uint32_t crc2, ModEntry& entry)
    {
        std::string extension = utf8(file.extension()), name = utf8(file.filename());
        std::transform(extension.begin(), extension.end(), extension.begin(), [](char c) { return static_cast<char>(c >= 'A' && c <= 'Z' ? c + 32 : c); });
        std::error_code ec;
        if ((extension != ".txt" && extension != ".cht") || name == "mod.txt" || std::filesystem::file_size(file, ec) > 4u * 1024u * 1024u || ec) return;
        std::ifstream in(file, std::ios::binary);
        const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        std::vector<gameshark::Cheat> cheats;
        gameshark::parse(text, crc1, crc2, cheats);
        for (const gameshark::Cheat& cheat : cheats)
        {
            if (cheat.usable) entry.cheats.push_back(cheat.name);
            else ++entry.unsupportedCheats;
        }
    }
}

std::vector<ModEntry> scanModEntries(const std::filesystem::path& modsRoot, const std::string& gameId,
                                     uint32_t crc1, uint32_t crc2)
{
    std::vector<ModEntry> found;
    if (modsRoot.empty() || gameId.empty()) return found;
    std::error_code ec;
    for (const char* type : { "Traducciones", "Hacks", "Trucos", "Texturas" })
    {
        const bool cheats = std::string(type) == "Trucos";
        const size_t first = found.size();
        for (const auto& item : std::filesystem::directory_iterator(modsRoot / gameId / type, ec))
        {
            const bool folder = item.is_directory(ec);
            // En Trucos tambien valen archivos sueltos: el APK los incluye igual
            if (!folder && !cheats) continue;
            ModEntry entry{ type, utf8(item.path().filename()) };
            if (folder)
            {
                std::ifstream manifest(item.path() / "mod.txt", std::ios::binary);
                std::string line;
                while (std::getline(manifest, line))
                {
                    while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
                    if (line.rfind("idioma=", 0) == 0) entry.language = line.substr(7);
                }
            }
            if (cheats)
            {
                if (!folder) readCheats(item.path(), crc1, crc2, entry);
                else
                    for (const auto& file : std::filesystem::recursive_directory_iterator(item.path(), ec))
                        if (file.is_regular_file(ec)) readCheats(file.path(), crc1, crc2, entry);
            }
            found.push_back(std::move(entry));
        }
        std::sort(found.begin() + first, found.end(), [](const ModEntry& a, const ModEntry& b) { return a.name < b.name; });
    }
    return found;
}

std::vector<ModPatch> scanModPatches(const std::filesystem::path& modsRoot, const std::string& gameId)
{
    std::vector<ModPatch> found;
    if (modsRoot.empty() || gameId.empty()) return found;
    std::error_code ec;
    for (const char* type : { "Traducciones", "Hacks" })
    {
        for (const auto& folder : std::filesystem::directory_iterator(modsRoot / gameId / type, ec))
        {
            if (!folder.is_directory(ec)) continue;
            std::ifstream manifest(folder.path() / "mod.txt", std::ios::binary);
            if (!manifest) continue;
            std::string line, language, patches;
            while (std::getline(manifest, line))
            {
                if (line.rfind("\xEF\xBB\xBF", 0) == 0) line.erase(0, 3);
                while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
                if (line.rfind("idioma=", 0) == 0) language = line.substr(7);
                else if (line.rfind("parches=", 0) == 0) patches = line.substr(8);
            }
            for (size_t from = 0; from < patches.size();)
            {
                size_t to = patches.find(';', from);
                if (to == std::string::npos) to = patches.size();
                std::string file = patches.substr(from, to - from);
                from = to + 1;
                std::replace(file.begin(), file.end(), '\\', '/');
                const std::filesystem::path relative = fromUtf8(file).lexically_normal();
                // Solo parches admitidos y dentro de la carpeta del mod
                if (relative.empty() || relative.is_absolute() || *relative.begin() == "..") continue;
                std::string extension = utf8(relative.extension());
                std::transform(extension.begin(), extension.end(), extension.begin(), [](char c) { return static_cast<char>(c >= 'A' && c <= 'Z' ? c + 32 : c); });
                if (extension != ".ips" && extension != ".bps" && extension != ".xdelta" && extension != ".vcdiff") continue;
                const std::filesystem::path full = folder.path() / relative;
                if (!std::filesystem::is_regular_file(full, ec)) continue;
                found.push_back({ type, utf8(folder.path().filename()), file, language, full });
            }
        }
    }
    std::sort(found.begin(), found.end(), [](const ModPatch& a, const ModPatch& b) {
        return std::tie(b.type, a.mod, a.file) < std::tie(a.type, b.mod, b.file);  // traducciones primero
    });
    return found;
}

namespace
{
    std::string lowerAscii(std::string text)
    {
        for (char& ch : text)
            if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch + 32);
        return text;
    }

    bool hasTag(const std::string& name, std::initializer_list<const char*> tags)
    {
        for (const char* tag : tags)
            if (name.find(tag) != std::string::npos) return true;
        return false;
    }

    // Palabra suelta: sin letras pegadas ("pal" si, "palace" no)
    bool hasWord(const std::string& name, const std::string& word)
    {
        auto letter = [](char ch) { return ch >= 'a' && ch <= 'z'; };
        for (size_t at = name.find(word); at != std::string::npos; at = name.find(word, at + 1))
            if ((at == 0 || !letter(name[at - 1])) && (at + word.size() >= name.size() || !letter(name[at + word.size()]))) return true;
        return false;
    }

    // Aviso para un .ips cuyo nombre nombra otra region o revision que la de la ROM (vacio si cuadra o no dice nada)
    std::string ipsWarning(const std::string& file, const std::vector<uint8_t>& rom)
    {
        if (rom.size() < 0x40) return {};
        const std::string name = lowerAscii(file);
        const char country = static_cast<char>(rom[0x3E]);
        const bool america = country == 'E', japan = country == 'J';
        const bool europe = country && std::string("PDFSIUXY").find(country) != std::string::npos;
        const std::string unchecked = " Un .ips no lo comprueba: el juego puede fallar.";
        if (america || japan || europe)
        {
            const bool saysAmerica = hasTag(name, { "(u)", "(usa)", "(us)" });
            const bool saysJapan = hasTag(name, { "(j)", "(japan)", "(jp)" });
            const bool saysEurope = hasTag(name, { "(e)", "(europe)", "(eur)" }) || hasWord(name, "pal");
            const bool saysNtsc = hasWord(name, "ntsc");
            const bool fits = (saysAmerica && america) || (saysJapan && japan) || (saysEurope && europe) || (saysNtsc && !europe);
            if ((saysAmerica || saysJapan || saysEurope || saysNtsc) && !fits)
                return std::string("Parece hecho para la versión ") +
                       (saysEurope ? "europea (PAL)" : saysJapan ? "japonesa" : saysAmerica ? "americana" : "NTSC") +
                       " y tu ROM es " + (europe ? "europea" : japan ? "japonesa" : "americana") + "." + unchecked;
        }
        // Solo marcas entre parentesis: un "v1.1" suelto suele ser la version del propio mod
        const int version = hasTag(name, { "(v1.0)" }) ? 0 : hasTag(name, { "(rev a)", "(rev 1)", "(v1.1)" }) ? 1
                          : hasTag(name, { "(rev b)", "(rev 2)", "(v1.2)" }) ? 2 : -1;
        if (version >= 0 && version != rom[0x3F])
            return "Parece hecho para la revisión 1." + std::to_string(version) + " y tu ROM es la 1." +
                   std::to_string(rom[0x3F]) + "." + unchecked;
        return {};
    }

    int formatRank(const std::string& extension) { return extension == ".bps" ? 0 : extension == ".ips" ? 2 : 1; }
}

void checkModPatches(std::vector<ModPatch>& patches, const std::vector<uint8_t>& rom, TaskProgress* task)
{
    // Huella (FNV-1a y tamano) de la ROM que produce cada parche
    std::vector<std::pair<uint64_t, size_t>> results(patches.size());
    for (size_t i = 0; i < patches.size(); ++i)
    {
        if (taskCancelled(task)) return;
        taskAdvance(task, static_cast<double>(i) / static_cast<double>(patches.size()));
        ModPatch& mod = patches[i];
        std::ifstream in(mod.path, std::ios::binary);
        const std::vector<uint8_t> patch((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        std::vector<uint8_t> out;
        std::string notes, error;
        if (patch.empty()) { mod.problem = "no se pudo leer el parche"; continue; }
        if (!applyRomPatch(rom, patch, out, notes, error)) { mod.problem = error; continue; }
        uint64_t hash = 1469598103934665603ull;
        for (const uint8_t byte : out) hash = (hash ^ byte) * 1099511628211ull;
        results[i] = { hash, out.size() };
        if (lowerAscii(utf8(mod.path.extension())) == ".ips") mod.warning = ipsWarning(mod.file, rom);
    }

    std::vector<bool> repeated(patches.size(), false);
    for (size_t i = 0; i < patches.size(); ++i)
    {
        if (repeated[i] || !patches[i].problem.empty()) continue;
        std::vector<size_t> same{ i };
        for (size_t j = i + 1; j < patches.size(); ++j)
            if (!repeated[j] && patches[j].problem.empty() && patches[j].type == patches[i].type && patches[j].mod == patches[i].mod &&
                results[j] == results[i]) same.push_back(j);
        auto rank = [&](size_t k) { return formatRank(lowerAscii(utf8(patches[k].path.extension()))); };
        const size_t kept = *std::min_element(same.begin(), same.end(), [&](size_t a, size_t b) { return rank(a) < rank(b); });
        for (const size_t k : same)
        {
            if (k == kept) continue;
            repeated[k] = true;
            patches[kept].twins.push_back(patches[k].file);
        }
    }
    // Si la version .bps o .xdelta del mismo archivo se ha rechazado, el .ips seguramente tampoco es para esta ROM
    for (ModPatch& ips : patches)
    {
        if (!ips.problem.empty() || !ips.warning.empty() || lowerAscii(utf8(ips.path.extension())) != ".ips") continue;
        for (const ModPatch& other : patches)
        {
            if (other.problem.empty() || other.path.parent_path() != ips.path.parent_path() || other.path.stem() != ips.path.stem()) continue;
            ips.warning = "La versión " + utf8(other.path.extension()) + " del mismo parche no sirve para tu ROM: este .ips seguramente tampoco.";
        }
    }
    size_t count = 0;
    for (size_t i = 0; i < patches.size(); ++i)
    {
        if (repeated[i]) continue;
        if (count != i) patches[count] = std::move(patches[i]);
        ++count;
    }
    patches.resize(count);
}

