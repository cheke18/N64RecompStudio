#include <cstdlib>
#include <unordered_set>
#define NOMINMAX
#include "AndroidExporter.h"
#include "RomPatcher.h"
#include "TaskProgress.h"
#include "../templates/android_ndk/app/src/main/cpp/libultra_sig.h"

#include <windows.h>
#include <wincodec.h>
#include <functional>
#include <fstream>
#include <sstream>
#include <filesystem>
#include <algorithm>
#include <cctype>
#include <cwchar>
#include <string>
#include <regex>
#include <set>
#include <tuple>
#include <map>
#include <vector>

namespace
{
    static bool isExcludedDir(const std::string& name)
    {
        // game_logos: solo se usa el del juego exportado (ver addGameIcon), nunca la coleccion entera
        return name == ".gradle" || name == "build" || name == ".cxx" || name == "game_logos";
    }

    bool copyDirectoryRecursive(const std::string& srcPath, const std::string& dstPath,
                                std::vector<std::string>& logs)
    {
        std::error_code ec;
        std::filesystem::path src(srcPath);
        std::filesystem::path dst(dstPath);

        if (!std::filesystem::exists(src, ec))
        {
            logs.push_back("ERROR: Directorio fuente no existe: " + srcPath);
            return false;
        }

        std::filesystem::create_directories(dst, ec);
        if (ec)
        {
            logs.push_back("ERROR: No se pudo crear el directorio destino: " + dstPath);
            return false;
        }

        for (const auto& entry : std::filesystem::recursive_directory_iterator(src, ec))
        {
            if (ec)
            {
                logs.push_back("ERROR: No se pudo recorrer el directorio: " + srcPath);
                return false;
            }

            auto rel = std::filesystem::relative(entry.path(), src, ec);
            if (ec)
            {
                logs.push_back("ERROR: No se pudo calcular la ruta relativa: " + srcPath);
                return false;
            }

            bool skip = false;
            for (const auto& component : rel)
            {
                if (isExcludedDir(component.string()))
                {
                    skip = true;
                    break;
                }
            }
            if (skip)
                continue;

            auto target = dst / rel;

            if (entry.is_directory())
            {
                std::filesystem::create_directories(target, ec);
                if (ec)
                {
                    logs.push_back("ERROR: No se pudo crear el directorio: " + target.string());
                    return false;
                }
            }
            else if (entry.is_regular_file())
            {
                std::filesystem::create_directories(target.parent_path(), ec);
                if (ec)
                {
                    logs.push_back("ERROR: No se pudo crear el directorio destino: " + target.string());
                    return false;
                }
                std::filesystem::copy_file(entry.path(), target,
                                           std::filesystem::copy_options::overwrite_existing, ec);
                if (ec)
                {
                    logs.push_back("ERROR: No se pudo copiar el archivo: " + entry.path().string());
                    return false;
                }
            }
        }

        return true;
    }

    // ---- Funciones de hardware de libultra ------------------------------------------------------
    // No se recompilan (TLB: usan cop0; frecuencia de audio: toca registros): se reconocen por sus
    // instrucciones en la ROM (en cualquier juego) y su stub llama al runtime.
    struct RomSection { uint32_t rom = 0, vram = 0, size = 0; };

    std::vector<RomSection> readRomSections(const std::filesystem::path& symbols)
    {
        std::vector<RomSection> sections;
        std::ifstream in(symbols);
        std::string line;
        auto value = [&line](size_t skip) { return static_cast<uint32_t>(std::strtoul(line.c_str() + skip, nullptr, 16)); };
        while (std::getline(in, line))
        {
            if (line.rfind("[[section]]", 0) == 0) sections.push_back({});
            else if (sections.empty()) continue;
            else if (line.rfind("rom = ", 0) == 0) sections.back().rom = value(6);
            else if (line.rfind("vram = ", 0) == 0) sections.back().vram = value(7);
            else if (line.rfind("size = ", 0) == 0) sections.back().size = value(7);
        }
        return sections;
    }

    // Los juegos que comprimen su codigo (p. ej. Banjo-Kazooie) llevan libultra dentro de un bloque. Devuelve los
    // sufijos "_cN" de los bloques que leen el registro Status (__osDisableInt): solo ellos admiten ganchos
    std::set<std::string> libultraBlocks(const std::filesystem::path& symbols, const std::vector<uint8_t>& rom)
    {
        std::set<std::string> blocks;
        std::ifstream in(symbols);
        std::string line;
        const std::regex function(R"(name = \"func_[0-9a-f]+(_c\d+)\")");
        uint32_t sectionRom = 0, sectionSize = 0;
        bool checked = true;
        while (std::getline(in, line))
        {
            if (line.rfind("rom = ", 0) == 0) { sectionRom = static_cast<uint32_t>(std::strtoul(line.c_str() + 6, nullptr, 16)); checked = false; }
            else if (line.rfind("size = ", 0) == 0) sectionSize = static_cast<uint32_t>(std::strtoul(line.c_str() + 7, nullptr, 16));
            std::smatch m;
            if (checked || !std::regex_search(line, m, function)) continue;
            checked = true;
            for (size_t at = sectionRom; at + 4 <= rom.size() && at < static_cast<size_t>(sectionRom) + sectionSize; at += 4)
                if (rom[at] == 0x40 && (rom[at + 1] & 0xE0u) == 0 && rom[at + 2] == 0x60 && rom[at + 3] == 0)  // mfc0 reg, Status
                { blocks.insert(m[1].str()); break; }
        }
        return blocks;
    }

    // Modulos USO (secciones ".uso_" de symbols.toml): overlays reubicables cuyas correcciones no puede calcular el C
    // porque apuntan a trozos que el juego reserva por separado y a otros modulos. Cada instruccion que el juego
    // corrige al cargar se deja leyendo su campo de la memoria
    struct UsoReloc { uint32_t type = 0; bool external = false; };
    struct UsoSection { uint32_t index = 0, rom = 0, vram = 0, size = 0; std::map<uint32_t, UsoReloc> relocs; };

    std::vector<UsoSection> readUsoSections(const std::filesystem::path& symbols)
    {
        std::vector<UsoSection> sections;
        std::ifstream in(symbols);
        std::string line;
        UsoSection current;
        uint32_t index = 0;
        bool open = false, uso = false;
        auto close = [&]() { if (open && uso) sections.push_back(current); if (open) ++index; };
        auto value = [](const std::string& s, size_t from) { return static_cast<uint32_t>(std::strtoul(s.c_str() + from, nullptr, 16)); };
        while (std::getline(in, line))
        {
            if (line.rfind("[[section]]", 0) == 0) { close(); current = UsoSection{}; current.index = index; open = true; uso = false; }
            else if (line.rfind("rom = ", 0) == 0) current.rom = value(line, 6);
            else if (line.rfind("vram = ", 0) == 0) current.vram = value(line, 7);
            else if (line.rfind("size = ", 0) == 0) current.size = value(line, 7);
            else if (line.rfind("name = \".uso_", 0) == 0) uso = true;
            else if (line.rfind("    # type = \"R_MIPS_", 0) == 0)
            {
                const size_t at = line.find("vram = 0x");
                if (at == std::string::npos) continue;
                UsoReloc r;
                r.type = line.find("R_MIPS_26") != std::string::npos ? 4u : line.find("R_MIPS_HI16") != std::string::npos ? 5u : 6u;
                r.external = line.find(" externa") != std::string::npos;
                current.relocs[value(line, at + 9)] = r;
            }
        }
        close();
        return sections;
    }

    const UsoSection* usoSectionAt(const std::vector<UsoSection>& sections, uint32_t vram)
    {
        for (const UsoSection& s : sections)
            if (vram >= s.vram && vram - s.vram < s.size) return &s;
        return nullptr;
    }

    // Direccion de una funcion generada (func_XXXXXXXX_rN o static_N_XXXXXXXX); 0 si el nombre es otro
    uint32_t functionAddress(const std::string& name)
    {
        if (name.rfind("func_", 0) == 0 && name.size() >= 13) return static_cast<uint32_t>(std::strtoul(name.substr(5, 8).c_str(), nullptr, 16));
        if (name.rfind("static_", 0) == 0 && name.size() >= 17) return static_cast<uint32_t>(std::strtoul(name.c_str() + name.size() - 8, nullptr, 16));
        return 0;
    }

    // Reescribe el C de los modulos USO: inmediatos reubicados leidos de la memoria (la base es la del modulo con el
    // que se entro, `uso_base`), llamadas a otro modulo por la direccion que dejo el juego en el `jal`, y los ganchos
    // de libultra por la misma firma con la que el interprete la reconoce (el programa principal va en un modulo)
    bool patchUsoModules(const std::filesystem::path& recompDir, const std::vector<UsoSection>& sections, const std::vector<uint8_t>& image,
                         bool& createThreadHooked, bool& hasThreadScheduler, std::vector<std::string>& logs)
    {
        {
            std::ofstream header(recompDir / "uso.h", std::ios::trunc);
            header << "#pragma once\n#include \"recomp.h\"\n"
                      "// Campos que el juego corrige al cargar un modulo, leidos de la instruccion que hay en memoria\n"
                      "#define USO_AT(off) ((gpr)(int32_t)(uso_base + (int32_t)(off)))\n"
                      "#define USO_HI(off) ((uint32_t)MEM_HU(2, USO_AT(off)))\n"
                      "#define USO_LO(off) ((int32_t)MEM_H(2, USO_AT(off)))\n"
                      "#define USO_CALL(off) (0x80000000u | (((uint32_t)MEM_W(0, USO_AT(off)) & 0x03FFFFFFu) << 2))\n";
            if (!header.good()) return false;
        }
        size_t immediates = 0, calls = 0, missed = 0;
        std::map<std::string, size_t> hooks;
        std::error_code ec;
        std::vector<std::filesystem::path> files;
        for (const auto& entry : std::filesystem::directory_iterator(recompDir, ec))
        {
            const std::string name = entry.path().filename().string();
            if (name.rfind("funcs_", 0) == 0 && entry.path().extension() == ".c") files.push_back(entry.path());
        }
        std::sort(files.begin(), files.end());
        for (const std::filesystem::path& file : files)
        {
            std::ifstream in(file);
            std::vector<std::string> out;
            std::string line;
            const UsoSection* section = nullptr;
            uint32_t immediateAt = 0, callAt = 0, type = 0;  // reubicacion pendiente de la ultima instruccion comentada
            bool unsignedImmediate = false, modified = false;
            while (std::getline(in, line))
            {
                const size_t text = line.find_first_not_of(" \t");
                if (line.rfind("RECOMP_FUNC void ", 0) == 0)
                {
                    const std::string name = line.substr(17, line.find('(', 17) - 17);
                    const uint32_t vram = functionAddress(name);
                    section = vram ? usoSectionAt(sections, vram) : nullptr;
                    immediateAt = callAt = 0;
                    if (section)
                    {
                        std::string added = "\n    const int32_t uso_base = section_addresses[" + std::to_string(section->index) + "]; (void)uso_base;";
                        const n64sig::Match m = n64sig::classify([&](uint32_t pc, uint32_t& word) {
                            if (pc < section->vram || pc - section->vram + 4u > section->size) return false;
                            const size_t at = static_cast<size_t>(section->rom) + (pc - section->vram);
                            if (at + 4 > image.size()) return false;
                            word = (static_cast<uint32_t>(image[at]) << 24) | (static_cast<uint32_t>(image[at + 1]) << 16) |
                                   (static_cast<uint32_t>(image[at + 2]) << 8) | static_cast<uint32_t>(image[at + 3]);
                            return true;
                        }, vram, true);
                        // (el que ya lo lleve de la busqueda por texto conserva el suyo)
                        if (m.name && line.find("n64_o") == std::string::npos)
                        {
                            const std::string hook = m.name;
                            if (hook == "n64_on_os_create_thread")
                            {
                                added += "\n    n64_creator_gp = (uint32_t)ctx->r28; n64_on_os_create_thread(rdram, (uint32_t)ctx->r4, (uint32_t)ctx->r5, (uint32_t)ctx->r6, (uint32_t)ctx->r7, (uint32_t)n64_mem_read32(rdram, (uint64_t)(ctx->r29 + 0x10)));";
                                createThreadHooked = true;
                            }
                            // (un modulo que espera dando vueltas a osYieldThread no puede tomar el candado en cada una)
                            else added += "\n    " + (hook == "n64_os_yield_thread" ? std::string("n64_os_yield_module") : hook) +
                                          (m.replaces ? "(rdram, ctx); return;" : "(rdram, ctx);");
                            if (hook == "n64_os_start_thread") hasThreadScheduler = true;
                            ++hooks[hook];
                        }
                        line.insert(line.find('{') + 1, added);
                        line.insert(0, "#include \"uso.h\"\n");
                        modified = true;
                    }
                }
                else if (section && text != std::string::npos && line.compare(text, 5, "// 0x") == 0)
                {
                    const uint32_t at = static_cast<uint32_t>(std::strtoul(line.c_str() + text + 5, nullptr, 16));
                    if (immediateAt) ++missed;
                    immediateAt = 0;
                    const auto reloc = section->relocs.find(at);
                    if (reloc != section->relocs.end())
                    {
                        if (reloc->second.type != 4u)
                        {
                            immediateAt = at;
                            type = reloc->second.type;
                            unsignedImmediate = type == 5u || line.find(": ori ") != std::string::npos;
                        }
                        else if (reloc->second.external) callAt = at;
                    }
                }
                else if (section && text != std::string::npos)
                {
                    if (immediateAt)
                    {
                        const size_t found = line.find("0X");
                        if (found != std::string::npos)
                        {
                            size_t begin = found, end = found + 2;
                            if (begin && line[begin - 1] == '-') --begin;
                            while (end < line.size() && std::isxdigit(static_cast<unsigned char>(line[end]))) ++end;
                            char macro[32];
                            std::snprintf(macro, sizeof(macro), "%s(0x%X)", unsignedImmediate ? "USO_HI" : "USO_LO", immediateAt - section->vram);
                            line.replace(begin, end - begin, macro);
                            immediateAt = 0;
                            ++immediates;
                        }
                    }
                    const size_t paren = line.find("(rdram, ctx);", text);
                    if (paren != std::string::npos && (line.compare(text, 5, "func_") == 0 || line.compare(text, 7, "static_") == 0))
                    {
                        const std::string callee = line.substr(text, paren - text);
                        if (callAt)
                        {
                            char call[64];
                            std::snprintf(call, sizeof(call), "LOOKUP_FUNC(USO_CALL(0x%X))", callAt - section->vram);
                            line.replace(text, paren - text, call);
                            callAt = 0;
                            ++calls;
                        }
                        else if (usoSectionAt(sections, functionAddress(callee)) == section)
                            line.insert(text, "section_addresses[" + std::to_string(section->index) + "] = uso_base; ");
                    }
                }
                out.push_back(line);
            }
            in.close();
            if (!modified) continue;
            std::ofstream rewritten(file, std::ios::trunc);
            for (const std::string& l : out) rewritten << l << "\n";
            if (!rewritten.good()) return false;
        }
        logs.push_back("Modulos USO: " + std::to_string(sections.size()) + "; campos reubicados leidos de la memoria: " +
                       std::to_string(immediates) + ", llamadas a otro modulo: " + std::to_string(calls) + ", sin sitio: " + std::to_string(missed));
        for (const auto& hook : hooks) logs.push_back("Gancho de libultra (modulo): " + hook.first + " x" + std::to_string(hook.second));
        return true;
    }

    // Overlays reubicables (funciones func_XXXXXXXX_rN): el juego los carga donde tiene sitio, asi que el runtime
    // los reconoce por sus instrucciones, sin contar los campos que cambian al reubicar
    std::string relocatableTables(const std::filesystem::path& symbols, const std::vector<uint8_t>& rom,
                                  const std::set<std::string>& interpretedStubs)
    {
        struct Section { uint32_t index = 0, rom = 0, vram = 0; std::vector<std::pair<uint32_t, uint32_t>> functions;
                         std::vector<std::string> names; std::map<uint32_t, uint32_t> masks; };  // vram -> clase de mascara
        std::vector<Section> sections;
        {
            std::ifstream in(symbols);
            std::string line;
            Section current;
            uint32_t index = 0;
            bool open = false, relocatable = false;
            auto close = [&]() { if (open && relocatable) sections.push_back(current); if (open) ++index; };
            const std::regex function(R"(name = \"(func_\w+_r\d+)\", vram = 0x([0-9a-fA-F]+), size = 0x([0-9a-fA-F]+))");
            const std::regex reloc(R"(type = \"R_MIPS_(\w+)\", vram = 0x([0-9a-fA-F]+))");
            auto hex = [](const std::string& s) { return static_cast<uint32_t>(std::stoul(s, nullptr, 16)); };
            while (std::getline(in, line))
            {
                std::smatch m;
                if (line.rfind("[[section]]", 0) == 0) { close(); current = Section{}; current.index = index; open = true; relocatable = false; }
                else if (line.rfind("rom = ", 0) == 0) current.rom = static_cast<uint32_t>(std::strtoul(line.c_str() + 6, nullptr, 16));
                else if (line.rfind("vram = ", 0) == 0) current.vram = static_cast<uint32_t>(std::strtoul(line.c_str() + 7, nullptr, 16));
                else if (line.rfind("relocs = [", 0) == 0) relocatable = true;
                else if (std::regex_search(line, m, function))
                { current.functions.push_back({ hex(m[2].str()), hex(m[3].str()) }); current.names.push_back(m[1].str()); }
                else if (std::regex_search(line, m, reloc)) current.masks[hex(m[2].str())] = m[1].str() == "26" ? 2u : 1u;
            }
            close();
        }
        if (sections.empty()) return {};
        // Con modulos USO hay miles de funciones y cada llamada entre modulos pasa por aqui
        const std::vector<UsoSection> uso = readUsoSections(symbols);
        if (!uso.empty())
            for (Section& s : sections)
            {
                std::vector<std::pair<std::pair<uint32_t, uint32_t>, std::string>> sorted;
                const bool module = usoSectionAt(uso, s.vram) != nullptr;
                for (size_t i = 0; i < s.functions.size(); ++i)
                    if (!module || !interpretedStubs.count(s.names[i])) sorted.push_back({ s.functions[i], s.names[i] });
                std::sort(sorted.begin(), sorted.end());
                s.functions.clear(); s.names.clear();
                for (const auto& f : sorted) { s.functions.push_back(f.first); s.names.push_back(f.second); }
            }

        // Huella de `samples` instrucciones repartidas; `mask` guarda 2 bits por muestra: 0 entera, 1 sin los 16 bits
        // bajos (HI16 / LO16), 2 solo el codigo de operacion (salto)
        auto signature = [&](const Section& s, uint32_t vram, uint32_t words, uint32_t samples, uint64_t& mask, uint32_t& hash) {
            mask = 0; hash = 2166136261u;
            for (uint32_t k = 0; k < samples; ++k)
            {
                const uint32_t at = vram + static_cast<uint32_t>(static_cast<uint64_t>(words) * k / samples) * 4u;
                const size_t off = static_cast<size_t>(s.rom) + (at - s.vram);
                uint32_t w = off + 4 <= rom.size() ? (static_cast<uint32_t>(rom[off]) << 24) | (static_cast<uint32_t>(rom[off + 1]) << 16) |
                                                     (static_cast<uint32_t>(rom[off + 2]) << 8) | static_cast<uint32_t>(rom[off + 3]) : 0u;
                const auto found = s.masks.find(at);
                const uint32_t kind = found == s.masks.end() ? 0u : found->second;
                w &= kind == 0u ? 0xFFFFFFFFu : kind == 1u ? 0xFFFF0000u : 0xFC000000u;
                mask |= static_cast<uint64_t>(kind) << (2 * k);
                hash = (hash ^ w) * 16777619u;
            }
        };

        std::ostringstream out, functions, table;
        out << "\n// Overlays reubicables\n"
               "extern int32_t* section_addresses;\n"
               "typedef struct { uint32_t offset, words, hash; uint64_t mask; recomp_func_t* fn; } RelocFunc;\n"
               "typedef struct { uint32_t index, words, first, count, hash; uint64_t mask; } RelocSection;\n";
        uint32_t first = 0, highest = 0;
        for (const Section& s : sections)
        {
            uint32_t end = s.vram, count = 0;
            for (size_t i = 0; i < s.functions.size(); ++i)
            {
                const uint32_t vram = s.functions[i].first, words = s.functions[i].second / 4u;
                if (!words) continue;
                uint64_t mask; uint32_t hash;
                signature(s, vram, words, (std::min)(words, 32u), mask, hash);
                functions << "    { 0x" << std::hex << (vram - s.vram) << "u, 0x" << words << "u, 0x" << hash << "u, 0x" << mask << "ull, " << s.names[i] << " },\n";
                end = (std::max)(end, vram + words * 4u);
                ++count;
            }
            if (!count) continue;
            uint64_t mask; uint32_t hash;
            signature(s, s.vram, (end - s.vram) / 4u, (std::min)((end - s.vram) / 4u, 32u), mask, hash);
            table << "    { " << std::dec << s.index << "u, 0x" << std::hex << (end - s.vram) / 4u << "u, " << std::dec << first << "u, " << count
                  << "u, 0x" << std::hex << hash << "u, 0x" << mask << "ull },\n";
            first += count;
            highest = (std::max)(highest, s.index);
        }
        out << "static const RelocFunc kRelocFuncs[] = {\n" << functions.str() << "};\n"
            << "static const RelocSection kRelocSections[] = {\n" << table.str() << "};\n"
            << "#define RELOC_SECTIONS (sizeof(kRelocSections) / sizeof(kRelocSections[0]))\n"
            << "static int32_t s_sectionAddress[" << (highest + 1) << "];\n"
            << "static uint32_t s_loadedAt[RELOC_SECTIONS];  // direccion donde se vio cada overlay; 0 = nunca\n"
               "static int reloc_matches(uint32_t vram, uint32_t words, uint64_t mask, uint32_t expected) {\n"
               "    if ((vram & 0x007FFFFFu) + words * 4u > 0x00800000u) return 0;\n"
               "    const uint32_t* code = (const uint32_t*)(n64_rdram_base + (vram & 0x007FFFFFu));\n"
               "    const uint32_t samples = words < 32u ? words : 32u;\n"
               "    uint32_t hash = 2166136261u;\n"
               "    for (uint32_t s = 0; s < samples; ++s) {\n"
               "        const uint32_t kind = (uint32_t)(mask >> (2 * s)) & 3u;\n"
               "        const uint32_t keep = kind == 0u ? 0xFFFFFFFFu : kind == 1u ? 0xFFFF0000u : 0xFC000000u;\n"
               "        hash = (hash ^ (code[(uint64_t)words * s / samples] & keep)) * 16777619u;\n"
               "    }\n"
               "    return hash == expected;\n"
               "}\n"
               "static recomp_func_t* reloc_lookup(uint32_t vram) {\n"
               "    if (vram < 0x80000400u || vram >= 0x80800000u || (vram & 3u)) return missing_lookup;\n"
               "    section_addresses = s_sectionAddress;\n"
               "    for (size_t i = 0; i < RELOC_SECTIONS; ++i) {\n"
               "        const RelocSection* s = &kRelocSections[i];\n"
               "        const uint32_t base = s_loadedAt[i];\n"
               "        if (!base || vram - base >= s->words * 4u || !reloc_matches(base, s->words, s->mask, s->hash)) continue;\n"
            << (uso.empty()
                ? "        for (uint32_t f = s->first; f < s->first + s->count; ++f)\n"
                  "            if (kRelocFuncs[f].offset == vram - base) { s_sectionAddress[s->index] = (int32_t)base; return kRelocFuncs[f].fn; }\n"
                // Busqueda binaria; lo que cae en un modulo cargado y no es comienzo de funcion lo atiende el interprete
                : "        uint32_t lo = s->first, hi = s->first + s->count;\n"
                  "        while (lo < hi) { const uint32_t mid = lo + (hi - lo) / 2; if (kRelocFuncs[mid].offset < vram - base) lo = mid + 1; else hi = mid; }\n"
                  "        if (lo < s->first + s->count && kRelocFuncs[lo].offset == vram - base) { s_sectionAddress[s->index] = (int32_t)base; return kRelocFuncs[lo].fn; }\n"
                  "        return missing_lookup;\n")
            << "    }\n"
               "    for (size_t i = 0; i < RELOC_SECTIONS; ++i) {\n"
               "        const RelocSection* s = &kRelocSections[i];\n"
               "        for (uint32_t f = s->first; f < s->first + s->count; ++f) {\n"
               "            const RelocFunc* r = &kRelocFuncs[f];\n"
               "            const uint32_t base = vram - r->offset;\n"
               "            if (base < 0x80000400u || (base & 7u) || !reloc_matches(vram, r->words, r->mask, r->hash) ||\n"
               "                !reloc_matches(base, s->words, s->mask, s->hash)) continue;\n"
               "            s_loadedAt[i] = base;\n"
               "            s_sectionAddress[s->index] = (int32_t)base;\n"
               "            return r->fn;\n"
               "        }\n"
               "    }\n"
               "    return missing_lookup;\n"
               "}\n";
        return out.str();
    }

    // true si `fname` es codigo del juego: de un overlay reubicable o de un bloque comprimido sin libultra
    bool isGameBlockFunction(const std::string& fname, const std::set<std::string>& libultra)
    {
        if (fname.rfind("func_", 0) == 0 && fname.find("_r", 5) != std::string::npos) return true;
        const size_t suffix = fname.find("_c", 5);
        return fname.rfind("func_", 0) == 0 && suffix != std::string::npos && !libultra.count(fname.substr(suffix));
    }

    // true si por `body` (desde la etiqueta hasta el salto atras) hay un camino que no llama a nadie, lee memoria, no
    // la escribe y no arrastra registros de una vuelta a la siguiente: el bucle espera ahi aunque otra rama suya llame a
    // funciones (bucle de fase de Knife Edge: `if (marca) { ...llamadas... } if (!fin) continue;`)
    // Con `writes` basta el camino sin llamadas que lea memoria, aunque escriba y recargue punteros: las esperas de los
    // emuladores de Namco Museum 64 descuentan un contador en memoria mientras otro hilo no cambie la marca
    bool idlePollPath(const std::string& body, bool writes = false)
    {
        std::set<std::string> pending, written, readFirst;
        bool live = true, loads = false;
        int depth = 0;
        for (size_t at = 0, next = 0; at < body.size(); at = next + 1)
        {
            next = (std::min)(body.find('\n', at), body.size());
            std::string line = body.substr(at, next - at);
            while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
            const size_t first = line.find_first_not_of(' ');
            if (first == std::string::npos) continue;
            line.erase(0, first);
            if (line.rfind("// 0x", 0) == 0)
            {
                if (!live || line.size() < 17) continue;
                std::istringstream in(line.substr(15));
                std::string op, rest;
                in >> op;
                std::getline(in, rest);
                static const std::set<std::string> stores{ "sb", "sh", "sw", "sd", "swl", "swr", "sdl", "sdr", "swc1", "sdc1", "sc", "scd" };
                static const std::set<std::string> reads{ "lb", "lbu", "lh", "lhu", "lw", "lwu", "ld" };
                if (stores.count(op) && !writes) return false;
                if (reads.count(op)) loads = true;
                std::vector<std::string> regs;
                for (size_t r = rest.find('$'); r != std::string::npos; r = rest.find('$', r + 1))
                {
                    size_t end = r + 1;
                    while (end < rest.size() && std::isalnum(static_cast<unsigned char>(rest[end]))) ++end;
                    regs.push_back(rest.substr(r, end - r));
                }
                if (regs.empty()) continue;
                const bool onlyReads = op[0] == 'b' || op[0] == 'j' || op.rfind("c.", 0) == 0 || op.rfind("mult", 0) == 0 ||
                                       op.rfind("div", 0) == 0 || op.rfind("dmult", 0) == 0 || op.rfind("ddiv", 0) == 0 || op.rfind("mt", 0) == 0;
                for (size_t i = onlyReads ? 0 : 1; i < regs.size(); ++i)
                    if (!written.count(regs[i])) readFirst.insert(regs[i]);
                if (onlyReads || regs[0] == "$zero") continue;
                if (readFirst.count(regs[0]) && !writes) return false;
                written.insert(regs[0]);
                continue;
            }
            const size_t jump = line.find("goto ");
            if (line.back() == ':' && (line.rfind("L_", 0) == 0 || line.rfind("after_", 0) == 0))
                live = live || pending.count(line.substr(0, line.size() - 1)) != 0;
            else if (jump != std::string::npos)
            {
                const size_t end = line.find(';', jump);
                if (live && end != std::string::npos)
                {
                    pending.insert(line.substr(jump + 5, end - jump - 5));
                    if (depth == 0) live = false;
                }
            }
            else if (line.find("(rdram, ctx)") != std::string::npos && line.find("LOOKUP_FUNC(") == std::string::npos) live = false;
            else if (depth == 0 && line.rfind("return;", 0) == 0) live = false;
            depth += static_cast<int>(std::count(line.begin(), line.end(), '{')) - static_cast<int>(std::count(line.begin(), line.end(), '}'));
        }
        return live && loads;
    }

    // Bucles de espera: vuelven atras releyendo memoria sin escribirla ni llamar a nadie (Donkey Kong 64 espera asi
    // al retrazo). En la consola la interrupcion desaloja al hilo; aqui el relevo solo se da en una llamada, asi
    // que se anade una. Devuelve cuantos bucles ha tocado
    int addSpinYields(std::string& code)
    {
        static const std::regex store(R"(// 0x[0-9A-F]{8}: (sb|sh|sw|sd|swl|swr|sdl|sdr|swc1|sdc1|sc|scd) )");
        static const std::regex load(R"(// 0x[0-9A-F]{8}: (lb|lbu|lh|lhu|lw|lwu|ld) )");
        int added = 0;
        for (size_t at = code.find("goto L_"); at != std::string::npos; at = code.find("goto L_", at + 7))
        {
            const size_t end = code.find(';', at);
            if (end == std::string::npos) break;
            const std::string label = "\n" + code.substr(at + 5, end - at - 5) + ":";
            // Un `b` incondicional hacia atras es el bucle principal de un hilo: aunque dentro haya llamadas, puede que en un
            // estado no pase por ninguna (Roadsters sondea sus colas y el retrazo tardaba 100 ms en desalojarlo)
            size_t comment = code.rfind("// 0x", at);  // el de la ranura de retardo; el salto es el anterior
            if (comment != std::string::npos && comment > 0) comment = code.rfind("// 0x", comment - 1);
            const bool endless = comment != std::string::npos && (code.compare(comment + 15, 2, "b ") == 0 || code.compare(comment + 15, 2, "j ") == 0);
            if (endless)
            {
                const size_t function = code.rfind("RECOMP_FUNC", at);
                const size_t earlier = code.rfind(label, at);
                if (earlier != std::string::npos && function != std::string::npos && earlier > function)
                {
                    static const std::string always = "n64_spin_yield(); ";
                    code.insert(at, always);
                    at += always.size();
                    ++added;
                    continue;
                }
            }
            // Un bucle largo que llama a funciones puede tener igualmente una rama que solo consulta memoria
            auto pollsInABranch = [&](bool stores) {
                const size_t back = at > 32000 ? at - 32000 : 0;
                const size_t start = code.substr(back, at - back).rfind(label);
                if (start == std::string::npos) return false;
                const std::string loop = code.substr(back + start, at - back - start);
                return loop.find("RECOMP_FUNC") == std::string::npos && idlePollPath(loop, stores);
            };
            auto yieldHere = [&]() {
                static const std::string idle = "n64_spin_yield(); ";
                code.insert(at, idle);
                at += idle.size();
                ++added;
            };
            const size_t from = at > 4000 ? at - 4000 : 0;  // un bucle de espera es corto
            const size_t found = code.substr(from, at - from).rfind(label);
            if (found == std::string::npos)  // salto hacia delante (o bucle largo)
            {
                if (pollsInABranch(false)) yieldHere();
                continue;
            }
            const std::string body = code.substr(from + found, at - from - found);
            // Las llamadas indirectas (`jalr` a un puntero de devolucion de llamada que suele valer 0) no impiden el relevo:
            // la funcion no se llama siempre (reposo del hilo principal de Hot Wheels)
            auto occurrences = [&body](const char* what) { size_t n = 0; for (size_t i = body.find(what); i != std::string::npos; i = body.find(what, i + 1)) ++n; return n; };
            const bool onlyIndirectCalls = occurrences("(rdram, ctx)") == occurrences("LOOKUP_FUNC(");
            if (body.find("RECOMP_FUNC") != std::string::npos) continue;
            if (!onlyIndirectCalls)
            {
                if (pollsInABranch(false)) yieldHere();
                else
                {
                    // Bucle corto que escribe y solo llama desde una rama: espera a otro hilo igual (una vuelta de cada 256)
                    size_t length = 0;
                    for (size_t i = body.find("// 0x"); i != std::string::npos; i = body.find("// 0x", i + 1)) ++length;
                    if (length <= 64 && pollsInABranch(true))
                    {
                        static const std::string slow = "n64_spin_yield_slow(); ";
                        code.insert(at, slow);
                        at += slow.size();
                        ++added;
                    }
                }
                continue;
            }
            // Un bucle corto que escribe una variable de trabajo y relee un contador que cambia otro hilo (el limitador de
            // cuadros de Madden 99: resta el retrazo actual al anterior y lo guarda en un short) tambien es una espera. Cede
            // solo una de cada 256 vueltas para no encarecer los bucles de copia
            const bool writes = std::regex_search(body, store);
            size_t instructions = 0;
            for (size_t i = body.find("// 0x"); i != std::string::npos; i = body.find("// 0x", i + 1)) ++instructions;
            if (writes && instructions > 24) continue;
            // sin cargas tambien (reposo `j a; a: j b; b: j a` del hilo principal de EA)
            const std::string call = writes ? "n64_spin_yield_slow(); " : "n64_spin_yield(); ";
            code.insert(at, call);
            at += call.size();
            ++added;
        }
        return added;
    }

    // Con FR=0 (el modo de los juegos de N64) $f(n) impar es la mitad alta de $f(n-1). N64Recomp lo respeta en
    // lwc1 / swc1 / mtc1 / mfc1 (f_odd), pero en la aritmetica usa una casilla aparte: el codigo que mezcla ambas
    // cosas calcula con basura (la animacion de personajes de Donkey Kong 64). Devuelve cuantos usos ha corregido
    int fixOddFloatRegisters(std::string& code)
    {
        const std::string prefix = "ctx->f";
        int fixed = 0;
        for (size_t at = code.find(prefix); at != std::string::npos; at = code.find(prefix, at + prefix.size()))
        {
            size_t end = at + prefix.size();
            int reg = 0, digits = 0;
            for (; end < code.size() && code[end] >= '0' && code[end] <= '9' && digits < 3; ++end, ++digits) reg = reg * 10 + (code[end] - '0');
            if (!digits || !(reg & 1) || reg > 31) continue;  // f_odd, o un registro par
            const bool single = code.compare(end, 3, ".fl") == 0;
            if (!single && code.compare(end, 5, ".u32l") != 0) continue;
            code.replace(at, end + (single ? 3 : 5) - at, prefix + std::to_string(reg - 1) + (single ? ".fh" : ".u32h"));
            ++fixed;
        }
        return fixed;
    }

    // Juegos compilados con FR=1 (32 registros de 64 bits; Shadow Man): guardan en la pila registros dobles impares, que con
    // FR=0 no existen. En ellos cada $f(n) es independiente y no se emparejan los impares con los pares
    bool usesFullFpuRegisters(const std::filesystem::path& recompDir)
    {
        static const std::regex oddSave(R"(: sdc1\s+\$f(\d*[13579]), \S+\(\$sp\))");
        std::error_code ec;
        int found = 0;
        for (const auto& entry : std::filesystem::directory_iterator(recompDir, ec))
        {
            if (entry.path().extension() != ".c" || entry.path().filename().string().rfind("funcs_", 0) != 0) continue;
            std::ifstream in(entry.path());
            std::string line;
            while (std::getline(in, line))
                if (line.find(": sdc1") != std::string::npos && std::regex_search(line, oddSave) && ++found >= 8) return true;
        }
        return false;
    }

    // El juego pone SR_FR en el hilo que usa los 32 registros (`__osSetSR(__osGetSR() | SR_FR)`, Battlezone): los demas
    // siguen con FR=0, como en la consola, y libultra cuenta con ello. `rom` va en big endian
    bool enablesFrPerThread(const std::vector<uint8_t>& rom)
    {
        const auto word = [&](size_t at) {
            return (static_cast<uint32_t>(rom[at]) << 24) | (static_cast<uint32_t>(rom[at + 1]) << 16) |
                   (static_cast<uint32_t>(rom[at + 2]) << 8) | static_cast<uint32_t>(rom[at + 3]);
        };
        for (size_t at = 0x1008; at + 12 <= rom.size(); at += 4)
            if (word(at) == 0x3C040400u && (word(at - 8) >> 26) == 3u && (word(at + 4) >> 26) == 3u &&  // jal; lui a0, 0x400; jal
                (word(at + 8) == 0x00442025u || word(at + 8) == 0x00822025u))                          // or a0, a0, v0
                return true;
        return false;
    }

    // N64Recomp puede dejar la variable de una tabla de saltos justo detras de una etiqueta, que en C no admite una
    // declaracion: se antepone una sentencia vacia
    int separateJumpTableDeclarations(std::string& code)
    {
        const std::string declaration = "gpr jr_addend_";
        int fixed = 0;
        for (size_t at = code.find(declaration); at != std::string::npos; at = code.find(declaration, at + declaration.size() + 2))
        {
            if (at >= 2 && code.compare(at - 2, 2, "; ") == 0) continue;
            code.insert(at, "; ");
            at += 2;
            ++fixed;
        }
        return fixed;
    }

    // Varios bloques de codigo pueden cargarse en la misma direccion y el analisis ver solo uno (Cruis'n USA carga en
    // 0x80025C80 bloques distintos): cada funcion de una seccion aparte comprueba al entrar que en memoria esta su
    // codigo y, si no, el interprete ejecuta lo que haya. Devuelve la comprobacion que se anade a cada funcion.
    // Las muestras son las de readSignatures: asi n64_function_matches nunca dice lo contrario. Todas, no unas pocas:
    // dos variantes de un modulo solo se distinguen en algunas direcciones (pistas de Mario Tennis) y con 8 se ejecutaba la otra
    // `loadAddress`: donde IPL3 deja el codigo principal; si este se enlazo mas arriba (vramShift) no se comprueba nada
    std::map<std::string, std::string> overlayGuards(const std::filesystem::path& symbols, const std::vector<uint8_t>& rom,
                                                     uint32_t loadAddress)
    {
        std::map<std::string, std::string> out;
        std::ifstream in(symbols);
        std::string line;
        uint32_t index = 0, sectionRom = 0, sectionVram = 0, mainVram = 0;
        const std::regex function(R"(name = \"(func_\w+)\", vram = 0x([0-9a-fA-F]+), size = 0x([0-9a-fA-F]+))");
        const std::regex relocatable(R"(_r\d+$)");
        while (std::getline(in, line))
        {
            if (line.rfind("[[section]]", 0) == 0) { ++index; continue; }
            if (line.rfind("rom = ", 0) == 0) sectionRom = static_cast<uint32_t>(std::strtoul(line.c_str() + 6, nullptr, 16));
            else if (line.rfind("vram = ", 0) == 0)
            {
                sectionVram = static_cast<uint32_t>(std::strtoul(line.c_str() + 7, nullptr, 16));
                if (index == 1) mainVram = sectionVram;
                if (index == 1 && mainVram >= loadAddress + 0x100000u && mainVram - loadAddress < 0x00800000u &&
                    (mainVram - loadAddress) % 0x10000u == 0) break;
            }
            std::smatch m;
            if (index < 2 || !std::regex_search(line, m, function) || std::regex_search(m[1].str(), relocatable)) continue;
            const uint32_t vram = static_cast<uint32_t>(std::stoul(m[2].str(), nullptr, 16));
            const uint32_t words = static_cast<uint32_t>(std::stoul(m[3].str(), nullptr, 16)) / 4u;
            const size_t start = static_cast<size_t>(sectionRom) + (vram - sectionVram);
            // Solo KSEG0 sin desfase: el codigo con TLB (0x7Fxxxxxx, 0x0Fxxxxxx) no se puede leer por su direccion
            if (vram < 0x80000400u || vram >= 0x80800000u || mainVram < 0x80000000u || !words || start + words * 4ull > rom.size()) continue;
            const uint32_t samples = (std::min)(words, 64u);
            std::string condition;
            uint32_t previous = 0xFFFFFFFFu;
            for (uint32_t pick = 0; pick < samples; ++pick)
            {
                const uint32_t at = static_cast<uint32_t>(static_cast<uint64_t>(words) * pick / samples);
                if (at == previous) continue;
                previous = at;
                const size_t from = start + at * 4ull;
                const uint32_t w = (static_cast<uint32_t>(rom[from]) << 24) | (static_cast<uint32_t>(rom[from + 1]) << 16) |
                                   (static_cast<uint32_t>(rom[from + 2]) << 8) | static_cast<uint32_t>(rom[from + 3]);
                char one[80];
                std::snprintf(one, sizeof(one), "%s*(const uint32_t*)(rdram + 0x%Xu) != 0x%08Xu",
                              condition.empty() ? "" : " || ", (vram & 0x007FFFFFu) + at * 4u, w);
                condition += one;
            }
            char call[96];
            std::snprintf(call, sizeof(call), ") { n64_interp_call(rdram, ctx, 0x%08Xu); return; }", vram);
            out[m[1].str()] = " if (" + condition + call;
        }
        return out;
    }

    // Texto de una funcion para reconocer firmas: sin la comprobacion de overlayGuards. Sus hasta 64 comparaciones (~4 KB)
    // la pasaban de los limites de tamano y __osDisableInt u osPiStartDma de un bloque comprimido quedaban sin gancho
    std::string signatureText(const std::string& code, size_t from, size_t to)
    {
        std::string body = code.substr(from, to - from);
        const size_t guard = body.find(" if (*(const uint32_t*)(rdram + ");
        if (guard != std::string::npos)
        {
            const size_t end = body.find(" return; }", guard);
            if (end != std::string::npos) body.erase(guard, end + 10 - guard);
        }
        return body;
    }

    // `j` fuera de los `window` bytes que se miran desde el principio: salto de cola, ahi acaba la funcion. Seguir
    // leyendo daba a la anterior lo que hace la siguiente (Mario Tennis: una rutina de 4 instrucciones delante de osMapTLB
    // se sustituia por ella y sus argumentos quedaban como entradas de la TLB)
    static bool isTailJump(uint32_t insn, uint32_t vram, uint32_t window)
    {
        return (insn >> 26) == 2u && (((insn << 2) - vram) & 0x0FFFFFFFu) >= window;
    }

    // Nombre de la funcion del runtime que sustituye a `fname` (func_XXXXXXXX / static_N_XXXXXXXX), o nullptr
    const char* hardwareHookFor(const std::string& fname, const std::vector<RomSection>& sections, const std::vector<uint8_t>& rom,
                                const std::set<std::string>& libultra)
    {
        if (fname.size() < 13) return nullptr;
        (void)libultra;
        const bool inBlock = fname.rfind("func_", 0) == 0 && fname.size() > 13;
        const uint32_t vram = static_cast<uint32_t>(std::strtoul(fname.c_str() + (inBlock ? 5 : fname.size() - 8), nullptr, 16));
        size_t start = 0;
        for (const RomSection& s : sections)
            if (vram >= s.vram && vram - s.vram < s.size) { start = static_cast<size_t>(s.rom) + (vram - s.vram); break; }
        if (start == 0) return nullptr;

        bool rangeLoop = false, writes = false, probes = false, pageMask = false, stackArg = false, loops = false, indexFromA0 = false, dacRate = false, aiDram = false, aiLen = false;
        size_t scannedTo = start;
        bool aiStatus = false;  // lee AI_STATUS (0x0C sobre 0xA4500000): __osAiDeviceBusy
        int aiOff[32];  // desplazamiento sobre 0xA4500000 que lleva cada registro (-1: otro valor)
        for (int& v : aiOff) v = -1;
        size_t farthest = start;   // salto condicional hacia delante mas lejano: un `jr ra` anterior no es el final
        for (size_t off = start; off + 4 <= rom.size() && off < start + 128 * 4; off += 4)
        {
            const uint32_t insn = (static_cast<uint32_t>(rom[off]) << 24) | (static_cast<uint32_t>(rom[off + 1]) << 16) |
                                  (static_cast<uint32_t>(rom[off + 2]) << 8) | static_cast<uint32_t>(rom[off + 3]);
            const uint32_t op = insn >> 26, rt = (insn >> 16) & 0x1Fu;
            scannedTo = off;
            if (off == start && insn == 0x40024800u) return "n64_os_get_count";           // mfc0 v0, Count
            if (off == start && insn == 0x46006109u) return "n64_f_to_ll";                // trunc.l.s $f4, $f12 (libgcc)
            if (insn == 0x42000002u) writes = true;                                      // tlbwi
            else if (insn == 0x42000008u) probes = true;                                 // tlbp
            else if ((insn & 0xFFE007FFu) == 0x40800000u)                                // mtc0
            {
                const uint32_t reg = (insn >> 11) & 0x1Fu;
                if (reg == 5) pageMask = true;
                if (reg == 0 && rt == 4) indexFromA0 = true;
            }
            else if (op == 0x23 && ((insn >> 21) & 0x1Fu) == 29 && (insn & 0xFFFFu) == 0x10) stackArg = true;
            else if (op == 0x0F) aiOff[rt] = (insn & 0xFFFFu) == 0xA450u ? 0 : -1;       // lui reg, 0xA450: base de los registros AI
            else if ((op == 0x0D || op == 0x09) && aiOff[(insn >> 21) & 0x1Fu] >= 0)     // ori / addiu reg, base, desplazamiento
                aiOff[rt] = op == 0x0D ? (aiOff[(insn >> 21) & 0x1Fu] | static_cast<int>(insn & 0xFFFFu)) : (aiOff[(insn >> 21) & 0x1Fu] + static_cast<int16_t>(insn & 0xFFFFu));
            else if (op == 0x23 && aiOff[(insn >> 21) & 0x1Fu] >= 0 && aiOff[(insn >> 21) & 0x1Fu] + static_cast<int16_t>(insn & 0xFFFFu) == 0x0C) aiStatus = true;
            else if (op == 0x2B && aiOff[(insn >> 21) & 0x1Fu] >= 0) {
                const int regOff = aiOff[(insn >> 21) & 0x1Fu] + static_cast<int16_t>(insn & 0xFFFFu);  // desplazamiento efectivo en AI
                if (regOff == 0x00) aiDram = true;
                else if (regOff == 0x04) aiLen = true;
                else if (regOff == 0x10) dacRate = true;
            }
            else if ((op == 0x05 || op == 0x15) && (insn & 0x8000u))                   // bne / bnel hacia atras
            {
                loops = true;
                const uint32_t a = (insn >> 21) & 0x1Fu;
                if ((a == 4 && rt == 5) || (a == 5 && rt == 4)) rangeLoop = true;       // cuenta de $a1 a $a0 (Conker)
            }
            if (op == 0x01 || (op >= 0x04 && op <= 0x07) || (op >= 0x14 && op <= 0x17))
            {
                const int32_t distance = static_cast<int16_t>(insn & 0xFFFFu);
                if (distance > 0) farthest = (std::max)(farthest, off + 4 + static_cast<size_t>(distance) * 4);
            }
            // osAiSetFrequency vuelve antes (frecuencia no valida) y escribe el registro despues
            if ((insn == 0x03E00008u || isTailJump(insn, vram, 128u * 4u)) && off >= farthest) break;
        }
        if (dacRate) return "n64_os_ai_set_frequency";
        if (aiDram && aiLen) return "n64_os_ai_set_next_buffer";
        if (aiStatus && !aiDram && !aiLen && !dacRate && !writes && !probes && !loops && scannedTo - start <= 64) return "n64_os_ai_device_busy";
        if (probes) return "n64_os_probe_tlb";
        if (!writes) return nullptr;
        if (pageMask && stackArg) return "n64_os_map_tlb";
        // Un bucle de `$a1` a `$a0` (Conker) libera un intervalo de entradas, no todas: la 0 conserva el mapa del arranque
        if (loops) return rangeLoop ? "n64_os_unmap_tlb_range" : "n64_os_unmap_tlb_all";
        if (indexFromA0 && !pageMask) return "n64_os_unmap_tlb";
        return nullptr;  // p. ej. osMapTLBRdb: solo depuracion
    }

    // Rutina propia del juego que escribe una entrada de la TLB (mtc0 PageMask y EntryHi + tlbwi/tlbwr), sin ser ninguna de las
    // de libultra que sustituye el runtime (Indiana Jones, Battle for Naboo: mapean su codigo en 0x40000000 en el arranque).
    // Se interpreta: el interprete ya emula tlbwi con los registros de CP0
    bool writesTlbEntry(const std::string& fname, const std::vector<RomSection>& sections, const std::vector<uint8_t>& rom)
    {
        if (fname.size() < 13) return false;
        const bool inBlock = fname.rfind("func_", 0) == 0 && fname.size() > 13;
        const uint32_t vram = static_cast<uint32_t>(std::strtoul(fname.c_str() + (inBlock ? 5 : fname.size() - 8), nullptr, 16));
        size_t start = 0;
        for (const RomSection& s : sections)
            if (vram >= s.vram && vram - s.vram < s.size) { start = static_cast<size_t>(s.rom) + (vram - s.vram); break; }
        if (start == 0) return false;
        bool entryHi = false, pageMask = false, write = false, paging = false, calls = false;
        for (size_t off = start; off + 4 <= rom.size() && off < start + 64 * 4; off += 4)
        {
            const uint32_t insn = (static_cast<uint32_t>(rom[off]) << 24) | (static_cast<uint32_t>(rom[off + 1]) << 16) |
                                  (static_cast<uint32_t>(rom[off + 2]) << 8) | static_cast<uint32_t>(rom[off + 3]);
            if (insn == 0x42000002u || insn == 0x42000006u) write = true;
            else if ((insn & 0xFFE007FFu) == 0x40800000u)
            {
                const uint32_t reg = (insn >> 11) & 0x1Fu;
                entryHi = entryHi || reg == 10;
                pageMask = pageMask || reg == 5;
                // Context / Wired: la preparacion de la cache de paginas del juego (Conker), que ademas reserva memoria
                paging = paging || reg == 4 || reg == 6;
            }
            if ((insn >> 26) == 3u) calls = true;
            if (insn == 0x03E00008u || isTailJump(insn, vram, 64u * 4u)) break;
        }
        return (write && entryHi && pageMask) || (paging && calls);
    }

    // Huella de cada funcion para distinguir overlays: FNV-1a de sus instrucciones (de 64 repartidas si es mayor)
    // `first` y `second`: sus dos primeras instrucciones; `hardware`: toca el coprocesador del sistema o la cache
    struct FunctionSignature { uint32_t words = 0, hash = 0, first = 0, second = 0; bool hardware = false; };

    std::map<std::string, FunctionSignature> readSignatures(const std::filesystem::path& symbols, const std::vector<uint8_t>& rom)
    {
        std::map<std::string, FunctionSignature> out;
        std::ifstream in(symbols);
        std::string line;
        uint32_t sectionRom = 0, sectionVram = 0;
        const std::regex function(R"(name = \"(\w+)\", vram = 0x([0-9a-fA-F]+), size = 0x([0-9a-fA-F]+))");
        while (std::getline(in, line))
        {
            if (line.rfind("rom = ", 0) == 0) sectionRom = static_cast<uint32_t>(std::strtoul(line.c_str() + 6, nullptr, 16));
            else if (line.rfind("vram = ", 0) == 0) sectionVram = static_cast<uint32_t>(std::strtoul(line.c_str() + 7, nullptr, 16));
            std::smatch m;
            if (!std::regex_search(line, m, function)) continue;
            const uint32_t vram = static_cast<uint32_t>(std::stoul(m[2].str(), nullptr, 16));
            const uint32_t words = static_cast<uint32_t>(std::stoul(m[3].str(), nullptr, 16)) / 4u;
            const size_t start = static_cast<size_t>(sectionRom) + (vram - sectionVram);
            if (!words || start + words * 4ull > rom.size()) continue;
            uint32_t hash = 2166136261u;
            const uint32_t samples = (std::min)(words, 64u);
            for (uint32_t s = 0; s < samples; ++s)
            {
                const size_t at = start + static_cast<size_t>(static_cast<uint64_t>(words) * s / samples) * 4u;
                const uint32_t w = (static_cast<uint32_t>(rom[at]) << 24) | (static_cast<uint32_t>(rom[at + 1]) << 16) |
                                   (static_cast<uint32_t>(rom[at + 2]) << 8) | static_cast<uint32_t>(rom[at + 3]);
                hash = (hash ^ w) * 16777619u;
            }
            auto word = [&rom](size_t at) -> uint32_t {
                if (at + 4 > rom.size()) return 0;
                return (static_cast<uint32_t>(rom[at]) << 24) | (static_cast<uint32_t>(rom[at + 1]) << 16) |
                       (static_cast<uint32_t>(rom[at + 2]) << 8) | static_cast<uint32_t>(rom[at + 3]);
            };
            // Solo cuenta el codigo que se puede alcanzar y las instrucciones bien formadas: detras de una funcion puede
            // haber datos que parezcan de COP0 (Banjo-Tooie: el texto que sigue a su repartidor de overlays lo dejaba
            // vacio y la introduccion se quedaba parada)
            bool hardware = false;
            for (uint32_t i = 0, farthest = 0; i < words && !hardware; ++i)
            {
                const uint32_t insn = word(start + i * 4ull), op = insn >> 26, rs = (insn >> 21) & 31u, funct = insn & 63u;
                if (op == 16u)  // mfc0 / mtc0 (y de 64 bits), o tlbr, tlbwi, tlbwr, tlbp y eret
                    hardware = rs >= 16u ? (insn & 0x01FFFFC0u) == 0 && (funct == 1 || funct == 2 || funct == 6 || funct == 8 || funct == 24)
                                         : (rs == 0 || rs == 1 || rs == 4 || rs == 5) && (insn & 0x7F8u) == 0;
                // `cache` es de hardware salvo Create_Dirty_Exclusive (0x0D), que solo es una pista de las copias y
                // rellenos rapidos (memcpy de Rogue Squadron: vacia, zlib no entregaba nada)
                else if (op == 47u) hardware = ((insn >> 16) & 31u) != 13u;
                const bool branch = op == 1u || (op >= 4u && op <= 7u) || (op >= 20u && op <= 23u) || (op == 17u && rs == 8u);
                const int32_t offset = static_cast<int16_t>(insn & 0xFFFFu);
                if (branch && offset > 0) farthest = (std::max)(farthest, i + 1u + static_cast<uint32_t>(offset));
                // Un salto incondicional (j, jr) sin saltos pendientes mas alla: tras su hueco de retardo ya no hay codigo de esta funcion
                if ((op == 2u || (op == 0u && funct == 8u)) && farthest <= i + 1u)
                {
                    const uint32_t delay = word(start + (i + 1u) * 4ull), delayOp = delay >> 26;
                    hardware = hardware || (i + 1u < words && ((delayOp == 47u && ((delay >> 16) & 31u) != 13u) || (delayOp == 16u && (delay & 0x7F8u) == 0)));
                    break;
                }
            }
            // Una rutina de hardware no calcula en coma flotante: si hay cuentas, es codigo del juego que solo toca el bit FR de
            // Status o la cache (Battle for Naboo: la inversa de la matriz de la camara, vacia, dejaba la mision sin mundo)
            if (hardware)
            {
                uint32_t sums = 0;
                for (uint32_t i = 0; i < words && sums < 4u; ++i)
                {
                    const uint32_t insn = word(start + i * 4ull), format = (insn >> 21) & 31u;
                    if ((insn >> 26) == 17u && (format == 16u || format == 17u) && (insn & 63u) < 4u) ++sums;
                    if (insn == 0x03E00008u) break;
                }
                if (sums >= 4u) hardware = false;
            }
            out[m[1].str()] = { words, hash, word(start), word(start + 4), hardware };
        }
        return out;
    }

    // Entrada de una tabla de overlays llamados por excepcion (Banjo-Tooie): `syscall` (o el `j` que el juego
    // escribe encima al cargar el overlay) seguido de la posicion de la funcion en `$t0`. El codigo cambia en
    // ejecucion, asi que debe leerse de la RDRAM
    bool isOverlayThunk(const std::string& body)
    {
        const size_t first = body.find("// 0x");
        if (first == std::string::npos) return false;
        const size_t second = body.find("// 0x", first + 5);
        if (second == std::string::npos) return false;
        static const std::regex jump(R"(^(j |syscall))"), offset(R"(^(addi|xori)\s+\$t0, \$zero,)");
        const std::string a = body.substr(body.find(": ", first) + 2, 40), b = body.substr(body.find(": ", second) + 2, 40);
        return std::regex_search(a, jump) && std::regex_search(b, offset);
    }

    // Funciones que calculan `$ra - 8` para saber desde que `jal` las llaman
    std::set<std::string> findCallerReaders(const std::filesystem::path& recompDir)
    {
        std::set<std::string> names;
        static const std::regex reads(R"(: addiu\s+\$\w+, \$ra, -0x8\b)");
        std::error_code ec;
        for (const auto& entry : std::filesystem::directory_iterator(recompDir, ec))
        {
            const std::string file = entry.path().filename().string();
            if (file.rfind("funcs_", 0) != 0 || entry.path().extension() != ".c") continue;
            std::ifstream in(entry.path());
            std::string line, current;
            while (std::getline(in, line))
            {
                const size_t tag = line.rfind("RECOMP_FUNC void ", 0) == 0 ? line.find('(') : std::string::npos;
                if (tag != std::string::npos) current = line.substr(17, tag - 17);
                else if (!current.empty() && line.find("$ra, -0x8") != std::string::npos && std::regex_search(line, reads)) names.insert(current);
            }
        }
        return names;
    }

    // Matematicas de Rare y rutinas en ensamblador: `or $a1, $ra, $zero; jal x; jr $a1`. El recompilador trata ese
    // `jr` como un salto indirecto; en codigo nativo es un retorno (seguirlo repetiria el resto de quien llamo)
    int fixReturnThroughRegister(std::string& fullC)
    {
        static const std::vector<std::string> names = { "zero", "at", "v0", "v1", "a0", "a1", "a2", "a3", "t0", "t1", "t2", "t3",
            "t4", "t5", "t6", "t7", "s0", "s1", "s2", "s3", "s4", "s5", "s6", "s7", "t8", "t9", "k0", "k1", "gp", "sp", "fp", "ra" };
        static const std::regex move(R"(// 0x[0-9A-F]+: (?:or|addu)\s+\$(\w+), \$ra, \$zero)");
        int fixed = 0;
        size_t pos = 0;
        while ((pos = fullC.find("RECOMP_FUNC void ", pos)) != std::string::npos)
        {
            size_t end = fullC.find("\n;}", pos);
            if (end == std::string::npos) break;
            std::string body = fullC.substr(pos, end - pos);
            bool changed = false;
            std::smatch m;
            for (auto from = body.cbegin(); std::regex_search(from, body.cend(), m, move); from = m.suffix().first)
            {
                const std::string reg = m[1].str();
                const auto found = std::find(names.begin(), names.end(), reg);
                if (found == names.end() || reg == "ra" || reg == "zero") continue;
                // Solo si nada mas escribe ese registro dentro de la funcion
                const std::regex writes(R"(// (0x[0-9A-F]+): (?!s[wbhd]|b|j|mtc|dmtc)[\w.]+\s+\$)" + reg + ",");
                std::set<std::string> writers;
                for (std::sregex_iterator it(body.begin(), body.end(), writes), last; it != last; ++it) writers.insert((*it)[1].str());
                if (writers.size() > 1) continue;
                const std::string call = "LOOKUP_FUNC(ctx->r" + std::to_string(found - names.begin()) + ")(rdram, ctx);";
                const std::regex jumps(R"(: jr\s+\$)" + reg + R"(\b)");
                std::smatch j;
                if (!std::regex_search(body, j, jumps)) continue;
                for (size_t at = body.find(call); at != std::string::npos; at = body.find(call, at))
                {
                    const std::string back = "/* retorno por $" + reg + " */;";
                    // La regex deja de ser valida al cambiar el texto: se recorre de nuevo desde el principio
                    body.replace(at, call.size(), back);
                    changed = true;
                    ++fixed;
                }
                break;
            }
            if (changed) { fullC.replace(pos, end - pos, body); end = pos + body.size(); }
            pos = end + 3;
        }
        return fixed;
    }

    // libultra compilada con GCC (Resident Evil 2 y otros): toca los mismos campos de OSThread, OSMesgQueue y OSTimer
    // que la de IDO pero reparte los registros de otra forma, asi que se reconoce por esos accesos. `replaces`: el
    // gancho sustituye a la funcion; si no, solo la observa
    const char* libultraGccHook(const std::string& body, bool& replaces)
    {
        // Instrucciones (de los comentarios), una por direccion y sin espacios repetidos
        std::string code;
        size_t lines = 0, calls = 0;
        std::set<std::string> seen;
        for (size_t at = body.find("// 0x"); at != std::string::npos; at = body.find("// 0x", at + 5))
        {
            if (!seen.insert(body.substr(at + 3, 10)).second) continue;  // las de los huecos de retardo salen repetidas
            const size_t end = body.find('\n', at);
            bool space = false;
            for (size_t i = body.find(':', at) + 2; i < end && i < body.size(); ++i)
            {
                if (body[i] == ' ' || body[i] == '\r') { space = true; continue; }
                if (space) code += ' ';
                space = false;
                code += body[i];
            }
            code += '\n';
            ++lines;
            if (code.size() > 5 && code.compare(code.rfind('\n', code.size() - 2) + 1, 4, "jal ") == 0) ++calls;
        }
        if (lines > 140) return nullptr;
        std::smatch m;
        auto has = [&code](const std::string& pattern) { return std::regex_search(code, std::regex(pattern)); };
        replaces = false;
        // osCreateThread: SR inicial 0xFF03 en el contexto del hilo (a veces armado con lui + ori, como en Conker)
        if (has(R"((ori|addiu) \$\w+, \$\w+, 0xFF03\n)") && has(R"(sw \$\w+, 0x118\(\$)") && has(R"(sh \$\w+, 0x10\(\$)"))
            return "n64_on_os_create_thread";
        // La de depuracion comprueba los argumentos y arma el SR en pasos (0x003FFF01 y luego `| 2`)
        if (has(R"(ori \$\w+, \$\w+, 0xFF01\n)") && has(R"(sw \$\w+, 0x118\(\$)") && has(R"(sw \$\w+, 0x11C\(\$)") &&
            has(R"(sw \$\w+, 0x128\(\$)") && has(R"(sh \$\w+, 0x10\(\$)"))
            return "n64_on_os_create_thread";
        // osYieldThread (GCC): sin argumentos, marca el hilo actual RUNNABLE (2) y llama a __osEnqueueAndYield
        if (lines >= 8 && lines <= 22 && calls == 3 && has(R"(addiu \$\w+, \$zero, 0x2\n)") && has(R"(sh \$\w+, 0x10\(\$\w+\)\n)") &&
            has(R"(lw \$\w+, 0x[0-9A-F]+\(\$\w+\)\n)") && !has(R"(\$a0, 0x\w+\(\$sp\))") && !has(R"(addu \$s\d, \$a0, \$zero\n)") && !has("slt") && !has("beq") && !has("bne"))
        {
            replaces = true;
            return "n64_os_yield_thread";
        }
        // La libultra de depuracion de GCC (Puzzle League, NFL Blitz 2001, ITF 2000) no optimiza: guarda los argumentos
        // en la pila y los relee desde `$fp`, y comprueba sus argumentos (mas llamadas y mas lineas)
        const bool debugBuild = has(R"(addu \$fp, \$sp, \$zero\n)");
        // GCC copia los argumentos a registros conservados con `addu`; IDO usa `or`: asi no se mira su libultra
        if (!debugBuild && !has(R"(addu \$s\d, \$a0, \$zero\n)")) return nullptr;
        // osSetEventMesg de depuracion: rechaza los eventos a partir del 23 e indexa la tabla (evento * 8)
        if (debugBuild && lines <= 80 && has(R"(sltiu \$\w+, \$\w+, 0x17\n)") && has(R"(sll \$\w+, \$\w+, 3\n)") && has(R"(sw \$\w+, 0x4\(\$)"))
            return "n64_on_os_set_event_mesg";
        // osSetEventMesg: indexa la tabla de eventos (evento * 8) y guarda cola y mensaje
        // (variante con un evento especial, p. ej. 14: una tercera llamada tras una comparacion `bne`: Harvest Moon 64)
        // Recibe tres argumentos y conserva el tercero: una funcion que programa temporizadores (Rainbow Six) indexaba de 8 en 8 con dos llamadas y pisaba el aviso SP
        if (lines <= 50 && (calls == 2 || (calls == 3 && has(R"(bne \$s\d, \$\w+, L_)"))) && has(R"(addu \$s\d, \$a2, \$zero\n)") && has(R"(sll \$\w+, \$\w+, 3\n)") && std::regex_search(code, m, std::regex(R"(sw \$\w+, 0x0\(\$(\w+)\)\n)")) &&
            code.find(", 0x4($" + m[1].str() + ")") != std::string::npos && !has("break ") && !has(R"(lhu )"))
            return "n64_on_os_set_event_mesg";
        // osViSetEvent: cola (0x10), mensaje (0x14) y periodo (0x2) en el contexto de video siguiente
        if (lines <= (debugBuild ? 70u : 40u) && (calls == 2 || (debugBuild && calls > 2 && calls <= 4)) &&  // (NBA Live 99: una hoja con esos campos)
            std::regex_search(code, m, std::regex(R"(sh \$\w+, 0x2\(\$(\w+)\)\n)")))
        {
            auto stores = [&](const char* field) { return has(std::string(R"(sw \$\w+, )") + field + R"(\(\$)" + m[1].str() + R"(\))"); };
            if (stores("0x10") && stores("0x14")) return "n64_on_os_vi_set_event";
        }
        replaces = true;
        // osSetTimer: borra los enlaces del OSTimer y guarda la cuenta (a2:a3), la cola y el mensaje
        if (lines <= 100 && calls >= 1 && std::regex_search(code, m, std::regex(R"(sw \$zero, 0x0\(\$(\w+)\)\n)")))
        {
            const std::string t = m[1].str();
            auto stores = [&](const std::string& value, const char* field) { return code.find("sw " + value + ", " + field + "($" + t + ")") != std::string::npos; };
            auto any = [&](const char* field) { return has(std::string(R"(sw \$\w+, )") + field + R"(\(\$)" + t + R"(\))"); };
            const bool interval = debugBuild ? any("0x10") && any("0x14") : stores("$a2", "0x10") && stores("$a3", "0x14");
            if (stores("$zero", "0x4") && interval && any("0x18") && any("0x1C"))
                return "n64_os_set_timer";
        }
        const bool state = has(R"(sh \$\w+, 0x10\(\$)");
        // Colas sin division (Mario Tennis): el indice circular se ajusta restando, asi que no hay `break 7`. osRecvMesg espera
        // con la cola vacia y avanza `first`; osSendMesg espera con ella llena y no lo toca (osJamMesg si, y no se toma)
        if (state && lines >= 30 && lines <= 120 && calls >= 3 && !has("break ") && has(R"(addiu \$\w+, \$zero, 0x8\n)") && has(R"(lw \$\w+, 0x14\(\$)"))
        {
            const bool first = has(R"(sw \$\w+, 0xC\(\$s\d\))");
            if (first && has(R"(lw (\$\w+), 0x8\(\$s\d\)\nbne \1, \$zero, )")) return "n64_os_recv_mesg";
            if (!first && has(R"(lw (\$\w+), 0x8\(\$s\d\)\nlw (\$\w+), 0x10\(\$s\d\)\nbne \1, \2, )")) return "n64_os_send_mesg";
        }
        // Colas: el que no puede seguir queda en espera (estado 8) sobre la cola
        if (lines >= 45 && calls >= 4 && state && has("break 7") && has(R"(addiu \$\w+, \$zero, 0x8\n)") && has("mfhi") &&
            has(R"(lw \$\w+, 0x10\(\$)") && has(R"(lw \$\w+, 0x14\(\$)"))
        {
            const bool full = has(R"(slt \$\w+, \$\w+, \$\w+\n)");        // compara ocupados con capacidad
            const bool first = has(R"(sw \$\w+, 0xC\(\$(?!sp)\w+\))");     // mueve el primer mensaje
            if (!full && first) return "n64_os_recv_mesg";
            if (full && !first) return "n64_os_send_mesg";
            return full ? "n64_os_jam_mesg" : nullptr;
        }
        // osStopThread: segun el estado (RUNNING 4, RUNNABLE 2, WAITING 8) deja el hilo en STOPPED (1) sin mirar prioridades
        if (state && lines >= 30 && lines <= 70 && calls >= 3 && has(R"(lhu \$\w+, 0x10\(\$)") && !has(R"(slt \$)") && !has("break ") &&
            has(R"(addiu \$\w+, \$zero, 0x1\n)") && has(R"(addiu \$\w+, \$zero, 0x2\n)") && has(R"(addiu \$\w+, \$zero, 0x4\n)") &&
            has(R"(addiu \$\w+, \$zero, 0x8\n)") && !has(R"(sw \$\w+, 0x4\(\$(?!sp)\w+\))"))
            return "n64_os_stop_thread";
        // osDestroyThread: lee el estado (0x10) sin escribirlo, saca el hilo de la lista de activos (siguiente en 0xC) y,
        // si es el actual, llama al despachador, que aqui no vuelve (EA / NBA Live 99)
        if (!state && lines >= 25 && lines <= (debugBuild ? 80u : 70u) && calls >= 3 && has(R"(lhu \$\w+, 0x10\(\$)") && !has(R"(slt \$)") && !has("break ") &&
            has(R"(addiu \$\w+, \$zero, 0x1\n)") && has(R"(lw \$\w+, 0xC\(\$)") && has(R"(sw \$\w+, 0xC\(\$)") && has(R"(bne \$s\d, \$\w+, L_)"))
            return "n64_os_destroy_thread";
        const bool compares = state && lines >= 25 && calls >= 3 && has(R"(lhu \$\w+, 0x10\(\$)") && has(R"(slt \$\w+, \$\w+, \$\w+\n)") &&
                              has(R"(addiu \$\w+, \$zero, 0x1\n)") && has(R"(addiu \$\w+, \$zero, 0x2\n)") && !has("break ");
        if (!compares) return nullptr;
        const bool storesPriority = has(R"(sw \$\w+, 0x4\(\$(?!sp)\w+\))");
        // osStartThread: segun este STOPPED (1) o WAITING (8) pasa a RUNNABLE (2); osSetThreadPri cambia la prioridad
        if (!storesPriority && has(R"(addiu \$\w+, \$zero, 0x8\n)") && !has(R"(addiu \$\w+, \$zero, 0x4\n)")) return "n64_os_start_thread";
        if (storesPriority && !has(R"(addiu \$\w+, \$zero, 0x8\n)")) return "n64_os_set_thread_pri";
        return nullptr;
    }

    // osViSetEvent de IDO con cualquier marco de pila (el de Banjo-Tooie y otros usa 0x18): guarda sus tres argumentos
    // en la pila, llama a dos funciones (desactivar y restaurar interrupciones) y los copia a los campos 0x10 (cola),
    // 0x14 (mensaje) y 0x2 (cada cuantos retrazos) del contexto de video. Se comprueba de donde sale cada valor
    bool isViSetEvent(const std::string& body)
    {
        if (body.size() > 6000 || body.find("n64_on_os_") != std::string::npos) return false;
        std::vector<std::string> code;
        std::set<std::string> seen;
        for (size_t at = body.find("// 0x"); at != std::string::npos; at = body.find("// 0x", at + 5))
        {
            if (!seen.insert(body.substr(at + 3, 10)).second) continue;  // las de los huecos de retardo salen repetidas
            const size_t end = body.find('\n', at);
            std::string line;
            bool space = false;
            for (size_t i = body.find(':', at) + 2; i < end && i < body.size(); ++i)
            {
                if (body[i] == ' ' || body[i] == '\r') { space = true; continue; }
                if (space) line += ' ';
                space = false;
                line += body[i];
            }
            code.push_back(line);
            if (code.size() > 45) return false;
        }
        static const std::regex enter(R"(addiu \$sp, \$sp, -0x([0-9A-F]+))"), load(R"((?:lw|lh|lhu) \$(\w+), 0x([0-9A-F]+)\(\$sp\))"),
            store(R"((sw|sh) \$(\w+), 0x([0-9A-F]+)\(\$(\w+)\))");
        long frame = -1;
        int calls = 0;
        std::map<std::string, long> source;  // registro -> posicion de la pila de la que se cargo
        bool saved[3] = {}, queue = false, message = false, retraces = false;
        for (const std::string& line : code)
        {
            std::smatch m;
            if (line.rfind("jal ", 0) == 0) ++calls;
            if (line.rfind("break", 0) == 0 || line.find("$a3") != std::string::npos) return false;
            if (frame < 0) { if (std::regex_match(line, m, enter)) frame = std::stol(m[1].str(), nullptr, 16); continue; }
            if (std::regex_match(line, m, load)) { source[m[1].str()] = std::stol(m[2].str(), nullptr, 16); continue; }
            if (!std::regex_match(line, m, store)) continue;
            const std::string value = m[2].str(), base = m[4].str();
            const long offset = std::stol(m[3].str(), nullptr, 16);
            if (base == "sp")
            {
                for (int i = 0; i < 3; ++i)
                    if (m[1].str() == "sw" && value == "a" + std::to_string(i) && offset == frame + i * 4) saved[i] = true;
                continue;
            }
            const auto from = source.find(value);
            if (from == source.end()) continue;
            if (m[1].str() == "sw" && offset == 0x10 && from->second == frame) queue = true;
            if (m[1].str() == "sw" && offset == 0x14 && from->second == frame + 4) message = true;
            if (m[1].str() == "sh" && offset == 0x2 && (from->second == frame + 8 || from->second == frame + 10)) retraces = true;
        }
        return calls == 2 && saved[0] && saved[1] && saved[2] && queue && message && retraces;
    }

    // osPiStartDma de la libultra con marco pequeno (Aidyn Chronicles, A Bug's Life...): arma el OSIoMesg igual que la de IDO
    // (tipo 0xB / 0xC en el campo 0x0, prioridad en 0x2, cola de retorno 0x4, RAM 0x8, cartucho 0xC, tamano 0x10) pero lee
    // sus argumentos 5..7 de la pila con otro marco, asi que no coincide con la firma de marco -0x28
    bool isCompactPiStartDma(const std::string& body)
    {
        if (body.size() > 6000 || body.find("break       7") != std::string::npos || body.find("n64_os_pi_start_dma") != std::string::npos) return false;
        auto has = [&body](const std::string& pattern) { return std::regex_search(body, std::regex(pattern)); };
        if (!has(R"(\$zero, 0xB\n)") || !has(R"(\$zero, 0xC\n)")) return false;
        std::smatch m;
        if (!std::regex_search(body, m, std::regex(R"(sh\s+\$\w+, 0x0\(\$(\w+)\))"))) return false;
        const std::string base = m[1].str();
        if (!has("sb\\s+\\$a1, 0x2\\(\\$" + base + "\\)")) return false;
        for (const char* offset : { "0x4", "0x8", "0xC", "0x10" })
            if (!has(std::string("sw\\s+\\$\\w+, ") + offset + "\\(\\$" + base + "\\)")) return false;
        // los tres ultimos argumentos (RAM, tamano, cola) vienen de la pila del llamador
        std::set<std::string> stackArgs;
        const std::regex stackLoad(R"(lw\s+\$\w+, (0x(?:2|3)[0-9A-F])\(\$sp\))");
        for (std::sregex_iterator it(body.begin(), body.end(), stackLoad), end; it != end; ++it) stackArgs.insert((*it)[1].str());
        return stackArgs.size() >= 3;
    }

    // Reconoce por su codigo (libultra compilada con IDO) las dos funciones que registran colas de eventos
    const char* libultraEventHook(const std::string& body)
    {
        if (isViSetEvent(body)) return "n64_on_os_vi_set_event";
        // osCreateMesgQueue: hoja que deja las dos listas en __osThreadTail y los contadores a cero
        if (body.size() < 1500 && body.find("jal ") == std::string::npos && body.find("n64_on_os_") == std::string::npos &&
            body.find("$zero, 0x8($a0)") != std::string::npos && body.find("$zero, 0xC($a0)") != std::string::npos &&
            body.find("$a2, 0x10($a0)") != std::string::npos && body.find("$a1, 0x14($a0)") != std::string::npos &&
            std::regex_search(body, std::regex(R"(sw\s+\$\w+, 0x0\(\$a0\))")))
            return "n64_on_os_create_mesg_queue";
        if (body.size() > 6000 || body.find("addiu       $sp, $sp, -0x28") == std::string::npos ||
            body.find("sw          $a2, 0x30($sp)") == std::string::npos || body.find("$a3") != std::string::npos ||
            body.find("break       7") != std::string::npos || body.find("n64_on_os_") != std::string::npos)
            return nullptr;
        auto has = [&body](const char* pattern) { return std::regex_search(body, std::regex(pattern)); };
        // osSetEventMesg: indexa la tabla de eventos (evento * 8) y guarda cola y mensaje
        if (has(R"(sll\s+\$t\d, \$t\d, 3\n)") && has(R"(sw\s+\$t\d, 0x0\(\$t\d\))") && has(R"(sw\s+\$t\d, 0x4\(\$t\d\))"))
            return "n64_on_os_set_event_mesg";
        // osViSetEvent: guarda cola (0x10), mensaje (0x14) y periodo (0x2) en el contexto de video siguiente
        if (has(R"(sw\s+\$t\d, 0x10\(\$t\d\))") && has(R"(sw\s+\$t\d, 0x14\(\$t\d\))") && has(R"(sh\s+\$t\d, 0x2\(\$t\d\))"))
            return "n64_on_os_vi_set_event";
        return nullptr;
    }

    // Rutinas setjmp / longjmp propias del juego (los procesos de Hudson: Bomberman, Mario Party), reconocidas por su
    // codigo: guardan o cargan $ra, $sp y $s0-$s7 en la estructura que apunta $a0. Nombre -> desplazamiento de $ra
    // `swaps`: cambio de proceso en una sola rutina (Mortal Kombat Mythologies, motor de Midway): guarda $ra, $sp y $s0-$s7 en la
    // estructura de $a1, llama a las rutinas que desactivan y restauran las interrupciones y carga los mismos registros de la de $a0.
    // Su longjmp tambien llama a esas rutinas (`jal`) y por eso no cumplia el patron de hoja: carga $ra y $s0-$s7 por $a0 y $sp por $s0
    // `restarts`: salto a un contexto nuevo (Mortal Kombat Trilogy reinicia asi un proceso al cambiar de pantalla): carga solo
    // $sp y $ra de la estructura y hace `jr $ra`. Sin tratarlo como un longjmp volvia a su llamador y la escena no cambiaba
    void findGuestSetjmp(const std::filesystem::path& dir, std::map<std::string, int>& setjmps, std::map<std::string, int>& longjmps, std::map<std::string, int>& swaps,
                         std::map<std::string, int>& restarts)
    {
        std::error_code ec;
        const std::regex restartRa(R"(: lw\s+\$ra, (0x[0-9A-Fa-f]+|-?\d+)\(\$s0\))");
        const std::regex restartSp(R"(: lw\s+\$sp, (0x[0-9A-Fa-f]+|-?\d+)\(\$s0\))");
        const std::regex restartSaved(R"(: (sw|sd)\s|: lw\s+\$s[0-7], )");
        const std::regex saved(R"((sw|lw)\s+\$(ra|sp|s[0-7]), (0x[0-9A-Fa-f]+|-?\d+)\(\$a0\))");
        const std::regex savedA1(R"((sw|lw)\s+\$(ra|sp|s[0-7]), (0x[0-9A-Fa-f]+|-?\d+)\(\$a1\))");
        for (const auto& entry : std::filesystem::directory_iterator(dir, ec))
        {
            if (entry.path().extension() != ".c" || entry.path().filename().string().rfind("funcs", 0) != 0) continue;
            std::ifstream in(entry.path(), std::ios::binary);
            const std::string code((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
            const std::string start = "RECOMP_FUNC void ";
            for (size_t at = code.find(start); at != std::string::npos;)
            {
                const size_t next = code.find(start, at + start.size());
                const std::string body = code.substr(at, next == std::string::npos ? std::string::npos : next - at);
                at = next;
                const bool hasCalls = body.find(": jal") != std::string::npos;
                std::smatch ra;
                if (body.size() < 6000 && body.find("$s0, $a0, $zero") != std::string::npos && std::regex_search(body, ra, restartRa) &&
                    std::regex_search(body, restartSp) && body.find(": jr          $ra") != std::string::npos && !std::regex_search(body, restartSaved))
                {
                    restarts[body.substr(start.size(), body.find('(') - start.size())] = static_cast<int>(std::strtol(ra[1].str().c_str(), nullptr, 0));
                    continue;
                }
                if (body.size() > 12000 || body.find("$s7, ") == std::string::npos || body.find("($a0)") == std::string::npos ||
                    (hasCalls && (body.size() > 9000 || body.find(": jr          $ra") == std::string::npos)))
                    continue;
                std::set<std::string> stores, loads;
                int storedRa = -1, loadedRa = -1;
                for (std::sregex_iterator it(body.begin(), body.end(), saved), end; it != end; ++it)
                {
                    const bool store = (*it)[1] == "sw";
                    (store ? stores : loads).insert((*it)[2].str());
                    if ((*it)[2] == "ra") (store ? storedRa : loadedRa) = static_cast<int>(std::strtol((*it)[3].str().c_str(), nullptr, 0));
                }
                const std::string name = body.substr(start.size(), body.find('(') - start.size());
                if (hasCalls)
                {
                    std::set<std::string> stores1;
                    int storedRa1 = -1;
                    for (std::sregex_iterator it(body.begin(), body.end(), savedA1), end; it != end; ++it)
                        if ((*it)[1] == "sw") {
                            stores1.insert((*it)[2].str());
                            if ((*it)[2] == "ra") storedRa1 = static_cast<int>(std::strtol((*it)[3].str().c_str(), nullptr, 0));
                        }
                    if (stores.empty() && loads.size() == 9 && loadedRa >= 0 && body.find("lw          $sp, ") != std::string::npos) {
                        if (stores1.size() == 10 && storedRa1 == loadedRa) swaps[name] = loadedRa;
                        else if (stores1.empty()) longjmps[name] = loadedRa;
                    }
                    continue;
                }
                if (stores.size() == 10 && storedRa >= 0 && loads.count("sp") == 0) setjmps[name] = storedRa;  // si ademas carga $sp es un cambio (findStackSwitches)
                else if (loads.size() == 10 && loadedRa >= 0)
                {
                    // Cambio de proceso en una hoja (Rugrats in Paris): guarda ra,sp,s0-s7 en $a1 y carga los de $a0 (sin llamadas)
                    std::set<std::string> stores1;
                    int storedRa1 = -1;
                    for (std::sregex_iterator it(body.begin(), body.end(), savedA1), end; it != end; ++it)
                        if ((*it)[1] == "sw") {
                            stores1.insert((*it)[2].str());
                            if ((*it)[2] == "ra") storedRa1 = static_cast<int>(std::strtol((*it)[3].str().c_str(), nullptr, 0));
                        }
                    if (stores1.size() == 10 && storedRa1 == loadedRa) swaps[name] = loadedRa;
                    else longjmps[name] = loadedRa;
                }
            }
        }
        if (setjmps.empty() || longjmps.empty()) { setjmps.clear(); longjmps.clear(); }
        if (longjmps.empty() && swaps.empty()) restarts.clear();
        // Un cambio sin el longjmp de su misma estructura (Off Road Challenge, Rugrats) se restaura ejecutando su propio cuerpo
    }

    // Arranque de una corrutina en la misma pila (Worms Armageddon, ver n64_coro_branch): solo prologo, `jal setjmp`, `bne v0, zero`
    // y, sin mas saltos, el `jalr` al cuerpo
    std::set<std::string> findCoroStarts(const std::filesystem::path& dir, const std::map<std::string, int>& setjmps)
    {
        std::set<std::string> found, targets;
        for (const auto& setjmp : setjmps)
        {
            std::string hex = setjmp.first.substr(5, 8);
            for (char& c : hex) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
            targets.insert("0x" + hex);
        }
        const std::regex instruction(R"(// 0x([0-9A-F]{8}): (\S+)\s*([^\r\n]*))");
        std::error_code ec;
        for (const auto& entry : std::filesystem::directory_iterator(dir, ec))
        {
            if (entry.path().extension() != ".c" || entry.path().filename().string().rfind("funcs", 0) != 0) continue;
            std::ifstream in(entry.path(), std::ios::binary);
            const std::string code((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
            const std::string start = "RECOMP_FUNC void ";
            for (size_t at = code.find(start); at != std::string::npos;)
            {
                const size_t next = code.find(start, at + start.size());
                const std::string body = code.substr(at, next == std::string::npos ? std::string::npos : next - at);
                at = next;
                if (body.size() > 40000 || body.find(": jalr") == std::string::npos) continue;
                std::map<std::string, std::pair<std::string, std::string>> code_;  // por direccion: el hueco de retardo sale repetido
                for (std::sregex_iterator it(body.begin(), body.end(), instruction), end; it != end; ++it)
                    code_.emplace((*it)[1].str(), std::make_pair((*it)[2].str(), (*it)[3].str()));
                int step = 0;  // 0 prologo, 1 hueco del jal, 2 hasta el bne, 3 hueco del bne, 4 hasta el jalr
                for (const auto& line : code_)
                {
                    const std::string& op = line.second.first;
                    const std::string& args = line.second.second;
                    const bool control = op[0] == 'j' || op[0] == 'b';
                    if (step == 0)
                    {
                        if (op == "jal" && targets.count(args.substr(0, 10)) != 0) { step = 1; continue; }
                        const bool store = op == "sw" || op == "sd" || op == "swc1" || op == "sdc1";
                        if (store ? args.find("($sp)") == std::string::npos
                                  : op != "addiu" && op != "addu" && op != "or" && op != "daddu" && op != "lui" && op != "nop") break;
                    }
                    else if (step == 1 || step == 3) ++step;
                    else if (step == 2)
                    {
                        if (op == "bne" && args.rfind("$v0, $zero", 0) == 0) step = 3;
                        else if (control) break;
                    }
                    else if (control)
                    {
                        if (op == "jalr") found.insert(body.substr(start.size(), body.find('(') - start.size()));
                        break;
                    }
                }
            }
        }
        return found;
    }

    // Arranque de un proceso en pila nueva (NBA Hangtime, motor de Midway): hoja de tres instrucciones `$sp = $a0; jr $a1; $a0 = $a2`.
    // Recompilada, el proceso corria anidado en la pila del que lo lanza y su longjmp saltaba despues a un marco ya liberado
    std::set<std::string> findStackSpawns(const std::filesystem::path& dir)
    {
        std::set<std::string> result;
        std::error_code ec;
        for (const auto& entry : std::filesystem::directory_iterator(dir, ec))
        {
            if (entry.path().extension() != ".c" || entry.path().filename().string().rfind("funcs", 0) != 0) continue;
            std::ifstream in(entry.path(), std::ios::binary);
            const std::string code((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
            const std::string start = "RECOMP_FUNC void ";
            for (size_t at = code.find(start); at != std::string::npos;)
            {
                const size_t next = code.find(start, at + start.size());
                const std::string body = code.substr(at, next == std::string::npos ? std::string::npos : next - at);
                at = next;
                if (body.size() > 2500 || body.find(": jal") != std::string::npos) continue;
                if (body.find(": or          $sp, $a0, $zero") == std::string::npos || body.find(": jr          $a1") == std::string::npos ||
                    body.find(": or          $a0, $a2, $zero") == std::string::npos)
                    continue;
                result.insert(body.substr(start.size(), body.find('(') - start.size()));
            }
        }
        return result;
    }

    // Cambio de proceso propio en una sola rutina (WWF Attitude, ECW Hardcore Revolution), cuando esta y su longjmp son destinos
    // `static_N_XXXXXXXX` (el juego los carga con el resto de su codigo y el recompilador no los traduce). Se leen de la ROM:
    //  - longjmp: hoja que carga $s0-$s7, $sp y $ra de la estructura que apunta $a0
    //  - cambio: guarda $ra y $sp en una estructura (`sw $ra, X($rb)`, `sw $sp, Y($rb)`), llama a otras rutinas y termina con
    //    `j longjmp`. La estructura del proceso que se va no tiene por que ser $a0
    // Con el programa descomprimido en la recompilacion (motor de EA: WCW Mayhem) las dos rutinas tienen cuerpo: la del
    // cambio se sustituye igual, porque recompilada su `j longjmp` era una llamada mas que volvia a quien la pidio
    struct StaticSwitch { std::string longjmpName; uint32_t longjmpAddr = 0; uint32_t raOffset = 0; uint32_t entry = 0; };
    struct StaticCoro { std::map<std::string, uint32_t> longjmps; std::map<std::string, StaticSwitch> switches; std::set<std::string> recompiled, definedSwitches; bool viaDefined = false; };

    StaticCoro findStaticTaskSwitch(const std::filesystem::path& dir, const std::vector<RomSection>& sections, const std::vector<uint8_t>& rom, bool includeDefined = false)
    {
        StaticCoro result;
        std::error_code ec;
        // Destinos sin traducir: `static_N_XXXXXXXX` o, en los juegos con bloques comprimidos, `func_xxxxxxxx_cN` sin cuerpo
        const std::regex call(R"(\b(static_(\d+)_([0-9A-F]{8})|func_([0-9a-f]{8})_c(\d+))\(rdram, ctx\);)");
        std::map<std::string, std::pair<size_t, uint32_t>> names;  // nombre -> (seccion, vram)
        std::set<std::string> defined;                              // funciones con cuerpo recompilado
        std::map<std::string, std::pair<size_t, uint32_t>> plainNames;  // funciones normales (solo si includeDefined)
        std::map<std::string, uint32_t> ends;                           // tras su ultima instruccion recompilada
        const std::regex body(R"(RECOMP_FUNC void (\w+)\()"), plain(R"(RECOMP_FUNC void (func_([0-9a-f]{8})(?:_c(\d+))?)\()");
        for (const auto& entry : std::filesystem::directory_iterator(dir, ec))
        {
            if (entry.path().extension() != ".c" || entry.path().filename().string().rfind("funcs", 0) != 0) continue;
            std::ifstream in(entry.path(), std::ios::binary);
            const std::string code((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
            for (std::sregex_iterator it(code.begin(), code.end(), body), end; it != end; ++it) defined.insert((*it)[1].str());
            // Juegos de EA (NHL Breakaway): el longjmp del motor es una rutina normal del codigo recompilado (el cambio de tarea que
            // salta a el si es un destino sin traducir). Solo se busca si el juego no tiene un setjmp/longjmp reconocido aparte
            if (includeDefined)
                for (std::sregex_iterator it(code.begin(), code.end(), plain), end; it != end; ++it)
                {
                    const uint32_t vram = static_cast<uint32_t>(std::strtoul((*it)[2].str().c_str(), nullptr, 16));
                    auto holds = [&](size_t k) { return k < sections.size() && vram >= sections[k].vram && vram - sections[k].vram < sections[k].size; };
                    size_t section = (*it)[3].matched ? std::strtoul((*it)[3].str().c_str(), nullptr, 10) : 0;
                    for (size_t k = 0; !holds(section) && k < sections.size(); ++k) section = holds(k) ? k : section;
                    if (!holds(section)) continue;
                    plainNames[(*it)[1].str()] = { section, vram };
                    const size_t from = static_cast<size_t>(it->position()), next = code.find("RECOMP_FUNC void ", from + 1);
                    const size_t last = code.rfind("// 0x", next == std::string::npos ? std::string::npos : next);
                    if (last != std::string::npos && last > from)
                        ends[(*it)[1].str()] = static_cast<uint32_t>(std::strtoul(code.c_str() + last + 3, nullptr, 16)) + 4u;
                }
            for (std::sregex_iterator it(code.begin(), code.end(), call), end; it != end; ++it)
            {
                const bool isStatic = (*it)[2].matched;
                names[(*it)[1].str()] = { std::strtoul((*it)[isStatic ? 2 : 5].str().c_str(), nullptr, 10),
                                          static_cast<uint32_t>(std::strtoul((*it)[isStatic ? 3 : 4].str().c_str(), nullptr, 16)) };
            }
        }
        auto fetch = [&](size_t section, uint32_t vram, size_t k, uint32_t& insn) {
            if (section >= sections.size() || vram < sections[section].vram || vram - sections[section].vram >= sections[section].size) return false;
            const size_t at = static_cast<size_t>(sections[section].rom) + (vram - sections[section].vram) + k * 4;
            if (at + 4 > rom.size()) return false;
            insn = (static_cast<uint32_t>(rom[at]) << 24) | (static_cast<uint32_t>(rom[at + 1]) << 16) | (static_cast<uint32_t>(rom[at + 2]) << 8) | static_cast<uint32_t>(rom[at + 3]);
            return true;
        };
        auto findLongjmps = [&]() {
        for (const auto& item : names)
            {
                std::set<uint32_t> loads;
                int loadedRa = -1;
                bool leaf = true, ended = false;
                for (size_t k = 0; k < 64; ++k)
                {
                    uint32_t insn = 0;
                    if (!fetch(item.second.first, item.second.second, k, insn)) { leaf = false; break; }
                    const uint32_t op = insn >> 26, rs = (insn >> 21) & 31u, rt = (insn >> 16) & 31u;
                    // Una llamada a una rutina vacia (`jr ra; nop`, un gancho de depuracion del motor de EA) no cuenta
                    uint32_t ret = 0, slot = 1;
                    const uint32_t callee = (item.second.second & 0xF0000000u) | ((insn & 0x3FFFFFFu) << 2);
                    if (op == 3 && fetch(item.second.first, callee, 0, ret) && ret == 0x03E00008u && fetch(item.second.first, callee, 1, slot) && !slot) continue;
                    if (op == 3 || op == 2) { leaf = false; break; }
                    if (insn == 0x03E00008u) { ended = true; break; }
                    if (op == 0x23 && rs == 4u && (rt == 31u || rt == 29u || (rt >= 16u && rt <= 23u))) {
                        loads.insert(rt);
                        if (rt == 31u) loadedRa = static_cast<int16_t>(insn & 0xFFFFu);
                    }
                }
                if (leaf && ended && loads.size() == 10 && loadedRa >= 0)
                {
                    result.longjmps[item.first] = static_cast<uint32_t>(loadedRa);
                    if (defined.count(item.first)) result.recompiled.insert(item.first);
                }
            }
        };
        findLongjmps();
        // Solo si el juego no lleva un longjmp sin traducir: el de NHL Breakaway es una rutina normal del codigo recompilado
        if (result.longjmps.empty() && includeDefined && !plainNames.empty())
        {
            for (const auto& item : plainNames) names[item.first] = item.second;
            result.viaDefined = true;
            findLongjmps();
        }
        if (result.longjmps.empty()) return result;
        // Un cambio con cuerpo al que nadie llama por su nombre tambien cuenta
        if (!result.recompiled.empty()) names.insert(plainNames.begin(), plainNames.end());
        for (const auto& item : names)
        {
            const bool hasBody = defined.count(item.first) != 0;
            if (result.longjmps.count(item.first) || (hasBody && (result.recompiled.empty() || !ends.count(item.first)))) continue;
            bool saveRa = false, saveSp = false;
            uint32_t base = 99, raOffset = 0;
            std::set<uint32_t> targets;
            for (size_t k = 0; k < 96; ++k)
            {
                uint32_t insn = 0;
                if (hasBody && item.second.second + k * 4 >= ends[item.first]) break;  // no seguir en la funcion siguiente
                if (!fetch(item.second.first, item.second.second, k, insn)) break;
                const uint32_t op = insn >> 26, rs = (insn >> 21) & 31u, rt = (insn >> 16) & 31u;
                if (insn == 0x03E00008u) break;
                if (op == 2) { targets.insert((item.second.second & 0xF0000000u) | ((insn & 0x3FFFFFFu) << 2)); continue; }
                if (op == 0x2B && rs != 29u && rs != 31u) {
                    if (rt == 31u) { saveRa = true; base = rs; raOffset = static_cast<uint32_t>(insn & 0xFFFFu); }
                    else if (rt == 29u && base == rs) saveSp = true;
                }
            }
            if (targets.empty() || !saveRa || !saveSp) continue;
            for (const auto& lj : result.longjmps)
                if (targets.count(names[lj.first].second) && names[lj.first].first == item.second.first && lj.second == raOffset)
                {
                    result.switches[item.first] = { lj.first, names[lj.first].second, raOffset, item.second.second };
                    if (hasBody) result.definedSwitches.insert(item.first);
                }
        }
        return result;
    }

    // Cambio de tarea propio (Chopper Attack): una rutina guarda $sp en una estructura, lo carga de otra y salta con un
    // registro que no es $ra a la direccion guardada en la pila nueva. `switches` hacen ese salto; `savers` guardan su
    // contexto y llaman a una de ellas
    // `raSwaps`: cambio en una sola rutina que guarda el contexto entero, carga el de otra pila y vuelve con `jr $ra`
    // (War Gods): el salto es el propio retorno
    struct StackSwitches { std::set<std::string> switches, savers, raSwaps; };

    StackSwitches findStackSwitches(const std::filesystem::path& dir)
    {
        StackSwitches result;
        std::map<std::string, std::string> candidates;
        // Guardado y restauracion en rutinas separadas (la biblioteca de tareas de EA: Rainbow Six): se emparejan por los
        // desplazamientos de $sp y $ra dentro de la estructura de la tarea
        std::vector<std::tuple<std::string, std::string, std::string>> raSavers, raRestores;  // nombre, desplazamiento de sp, de ra
        std::error_code ec;
        const std::regex store(R"(sw\s+\$sp, (0x[0-9A-F]+|-?\d+)\(\$(?!sp)\w+\))"), load(R"(lw\s+\$sp, (0x[0-9A-F]+|-?\d+)\(\$(?!sp)\w+\))"),
            jump(R"(: jr\s+\$(?!ra)\w+)");
        for (const auto& entry : std::filesystem::directory_iterator(dir, ec))
        {
            if (entry.path().extension() != ".c" || entry.path().filename().string().rfind("funcs", 0) != 0) continue;
            std::ifstream in(entry.path(), std::ios::binary);
            const std::string code((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
            const std::string start = "RECOMP_FUNC void ";
            for (size_t at = code.find(start); at != std::string::npos;)
            {
                const size_t next = code.find(start, at + start.size());
                const std::string body = code.substr(at, next == std::string::npos ? std::string::npos : next - at);
                at = next;
                {
                    static const std::regex spStore(R"(sw\s+\$sp, (0x[0-9A-F]+|-?\d+)\(\$(?!sp)\w+\))"), spLoad(R"(lw\s+\$sp, (0x[0-9A-F]+|-?\d+)\(\$(?!sp)\w+\))"),
                        raStore(R"(sw\s+\$ra, (0x[0-9A-F]+|-?\d+)\(\$(?!sp)\w+\))"), raLoad(R"(lw\s+\$ra, (0x[0-9A-F]+|-?\d+)\(\$(?!sp)\w+\))");
                    const bool storesSp = body.find("sw          $sp, ") != std::string::npos, loadsSp = body.find("lw          $sp, ") != std::string::npos;
                    std::smatch spAt, raAt;
                    if (!storesSp && loadsSp && body.find(": jal") == std::string::npos && body.find(": jr          $ra") != std::string::npos &&
                        std::regex_search(body, spAt, spLoad) && std::regex_search(body, raAt, raLoad))
                        raRestores.emplace_back(body.substr(start.size(), body.find('(') - start.size()), spAt[1].str(), raAt[1].str());
                    // La que guarda no llama a nadie por registro: con `jalr` es la marca de una salida de proceso (Mortal Kombat 4)
                    else if (storesSp && !loadsSp && body.find(": jalr") == std::string::npos && std::regex_search(body, spAt, spStore) && std::regex_search(body, raAt, raStore))
                        raSavers.emplace_back(body.substr(start.size(), body.find('(') - start.size()), spAt[1].str(), raAt[1].str());
                }
                if (body.find("sw          $sp, ") == std::string::npos || !std::regex_search(body, store)) continue;
                const std::string name = body.substr(start.size(), body.find('(') - start.size());
                static const std::regex storeRa(R"(sw\s+\$ra, (0x[0-9A-F]+|-?\d+)\(\$(?!sp)\w+\))"), loadRa(R"(lw\s+\$ra, (0x[0-9A-F]+|-?\d+)\(\$(?!sp)\w+\))");
                if (std::regex_search(body, load) && body.find(": jal") == std::string::npos && body.find(": jr          $ra") != std::string::npos &&
                    std::regex_search(body, storeRa) && std::regex_search(body, loadRa)) { result.raSwaps.insert(name); continue; }
                if (std::regex_search(body, load) && std::regex_search(body, jump)) result.switches.insert(name);
                else candidates[name] = body;
            }
        }
        for (const auto& candidate : candidates)
            for (const auto& name : result.switches)
                if (candidate.second.find(" " + name + "(rdram, ctx);") != std::string::npos) result.savers.insert(candidate.first);
        for (const auto& [restore, sp, ra] : raRestores)
            for (const auto& [saver, savedSp, savedRa] : raSavers)
                if (savedSp == sp && savedRa == ra) { result.raSwaps.insert(restore); result.savers.insert(saver); }
        return result;
    }

    // Planificador de tareas cooperativas (Rally Challenge 2000): el arranque guarda su $sp en una global y llama a la tarea
    // con `jalr`; el epilogo recupera ese $sp; la tarea cede guardando sus registros, apuntando como funcion propia a la
    // rutina que la reanuda y saltando al epilogo. Recompilado, ceder era una llamada mas y la tarea seguia en el sitio
    struct GreenTasks { std::string runner, epilogue, resume; uint32_t resumeAddr = 0; };

    GreenTasks findGreenTasks(const std::filesystem::path& dir)
    {
        std::map<std::string, std::string> epilogues, yields, runners;
        std::set<std::string> returns;
        std::error_code ec;
        const std::string start = "RECOMP_FUNC void ";
        const std::regex spToGlobal(R"(sw\s+\$sp, (0x[0-9A-F]+|-?\d+)\(\$(?!sp)\w+\))"),
            resumeAt(R"(lui\s+\$v0, 0x([0-9A-F]+)[\s\S]{0,200}?addiu\s+\$v0, \$v0, (-?)0x([0-9A-F]+))");
        for (const auto& entry : std::filesystem::directory_iterator(dir, ec))
        {
            if (entry.path().extension() != ".c" || entry.path().filename().string().rfind("funcs", 0) != 0) continue;
            std::ifstream in(entry.path(), std::ios::binary);
            const std::string code((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
            for (size_t at = code.find(start); at != std::string::npos;)
            {
                const size_t next = code.find(start, at + start.size());
                const std::string body = code.substr(at, next == std::string::npos ? std::string::npos : next - at);
                at = next;
                const std::string name = body.substr(start.size(), body.find('(') - start.size());
                if (body.find(": jr          $ra") != std::string::npos && body.find("lw          $ra, ") != std::string::npos) returns.insert(name);
                if (body.size() > 12000) continue;
                const bool restoresSp = body.find("addu        $sp, $v0, $zero") != std::string::npos;
                const bool savesSp = std::regex_search(body, spToGlobal);
                if (restoresSp && !savesSp && body.find(": jal") == std::string::npos && body.find(": jr          $ra") != std::string::npos) epilogues[name] = body;
                else if (restoresSp && savesSp && body.find("LOOKUP_FUNC(ctx->r") != std::string::npos) runners[name] = body;
                else if (savesSp && body.find(": j           L_") != std::string::npos) yields[name] = body;
            }
        }
        for (const auto& [name, body] : yields)
            for (const auto& [epilogue, unused] : epilogues)
            {
                std::smatch m;
                if (body.find(" " + epilogue + "(rdram, ctx);") == std::string::npos || !std::regex_search(body, m, resumeAt)) continue;
                const int low = static_cast<int>(std::strtol(m[3].str().c_str(), nullptr, 16)) * (m[2].length() ? -1 : 1);
                const uint32_t address = (static_cast<uint32_t>(std::strtoul(m[1].str().c_str(), nullptr, 16)) << 16) + static_cast<uint32_t>(low);
                char resume[24];
                std::snprintf(resume, sizeof(resume), "func_%08x", address);
                // El arranque es el que contiene el mismo epilogo a continuacion de su `jalr`
                if (returns.count(resume) && runners.size() == 1) return { runners.begin()->first, epilogue, resume, address };
            }
        return {};
    }

    // Salida de proceso al estilo longjmp (Mortal Kombat 4, motor de Midway): una rutina "marca" guarda $ra, $fp y $sp en una
    // estructura fija y llama al proceso con `jalr`; la rutina "salida" (hoja: carga $sp, $fp y $ra de esa estructura y hace
    // `jr $ra`) devuelve el control a quien llamo a la marca, abandonando las pilas del proceso. Recompilado, la salida solo
    // volvia a su llamador con la pila cambiada y el proceso seguia con basura (el hilo giraba sin pedir graficos)
    struct StackEscapes { std::set<std::string> escapes, marks; };

    StackEscapes findStackEscapes(const std::filesystem::path& dir)
    {
        StackEscapes result;
        std::error_code ec;
        const std::regex loadSp(R"(: lw\s+\$sp, (0x[0-9A-F]+|-?\d+)\(\$(?!sp)(\w+)\))"), storeSp(R"(: sw\s+\$sp, (0x[0-9A-F]+|-?\d+)\(\$(?!sp)(\w+)\))"),
            loadRa(R"(: lw\s+\$ra, (0x[0-9A-F]+|-?\d+)\(\$(?!sp)(\w+)\))"), storeRa(R"(: sw\s+\$ra, (0x[0-9A-F]+|-?\d+)\(\$(?!sp)(\w+)\))");
        for (const auto& entry : std::filesystem::directory_iterator(dir, ec))
        {
            if (entry.path().extension() != ".c" || entry.path().filename().string().rfind("funcs", 0) != 0) continue;
            std::ifstream in(entry.path(), std::ios::binary);
            const std::string code((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
            const std::string start = "RECOMP_FUNC void ";
            for (size_t at = code.find(start); at != std::string::npos;)
            {
                const size_t next = code.find(start, at + start.size());
                const std::string body = code.substr(at, next == std::string::npos ? std::string::npos : next - at);
                at = next;
                if (body.size() > 6000 || body.find("$sp, ") == std::string::npos) continue;
                const std::string name = body.substr(start.size(), body.find('(') - start.size());
                std::smatch a, b;
                if (body.find(": jalr") != std::string::npos)
                {   // marca: guarda $sp y $ra con la misma base (no $sp)
                    if (std::regex_search(body, a, storeSp) && std::regex_search(body, b, storeRa) && a[2] == b[2]) result.marks.insert(name);
                }
                else if (body.find(": jal") == std::string::npos && body.find(": jr          $ra") != std::string::npos && body.find("sw          $sp, ") == std::string::npos)
                {   // salida: hoja que carga $sp y $ra con la misma base
                    if (std::regex_search(body, a, loadSp) && std::regex_search(body, b, loadRa) && a[2] == b[2]) result.escapes.insert(name);
                }
            }
        }
        if (result.escapes.empty() || result.marks.empty()) { result.escapes.clear(); result.marks.clear(); }
        return result;
    }

    // `static_N_XXXXXXXX`: destino de un `jal` sin funcion propia en el mapa de simbolos. Se recorre su codigo
    // alcanzable: 1 = codigo corriente del juego (se puede interpretar), 2 = rutina de hardware (coprocesador del
    // sistema, cache, registros de perifericos o del nucleo; se deja vacia), 0 = no parece una funcion
    int classifyStatic(const std::vector<uint8_t>& rom, size_t start)
    {
        auto word = [&rom](size_t at) -> uint32_t {
            if (at + 4 > rom.size()) return 0;
            return (static_cast<uint32_t>(rom[at]) << 24) | (static_cast<uint32_t>(rom[at + 1]) << 16) |
                   (static_cast<uint32_t>(rom[at + 2]) << 8) | static_cast<uint32_t>(rom[at + 3]);
        };
        auto isHardware = [](uint32_t insn) {
            const uint32_t op = insn >> 26, rs = (insn >> 21) & 31u, rt = (insn >> 16) & 31u, rd = (insn >> 11) & 31u, high = insn & 0xFFFFu;
            if (op == 16u || (op == 47u && rt != 13u)) return true;                       // COP0, cache (0x0D no cuenta)
            // En 0xBF.. solo el PIF (0xBFC0) es un periferico: `lui 0xBF00` es la orden G_TRI1 que escribe el codigo de
            // dibujo (la rutina 3D de Wayne Gretzky quedaba vacia). En 0xA3..0xA8 solo las paginas con registros o
            // memoria: el resto son constantes (multiplicadores de division; 0xA7A35820 son 60 s en ciclos del contador).
            // Vacio el dibujo del aviso de Rat Attack, el boton A no lo cerraba y la partida se quedaba en pausa
            auto devicePage = [](uint32_t page) {
                return page == 0xA3F0u || page == 0xA400u || page == 0xA401u || page == 0xA404u || page == 0xA408u ||
                       (page >= 0xA410u && page <= 0xA4A0u && (page & 0xFu) == 0u) ||  // RDP, MI, VI, AI, PI, RI, SI
                       (page >= 0xA500u && page <= 0xA510u) || page == 0xA600u ||      // 64DD
                       page == 0xA801u || (page >= 0xA800u && page <= 0xA810u && (page & 3u) == 0u);  // SRAM y sus bancos, Flash
            };
            if (op == 15u && (devicePage(high) || high == 0xBFC0u)) return true;           // MMIO
            if (op == 2u || op == 3u || op == 17u) return false;
            // En las cargas y guardados del FPU, rt es un registro de coma flotante: $f26 no es $k0
            if (op == 49u || op == 53u || op == 57u || op == 61u) return rs == 26u || rs == 27u;
            return rs == 26u || rs == 27u || rt == 26u || rt == 27u || (op == 0u && (rd == 26u || rd == 27u));  // $k0, $k1
        };
        // Una rutina que solo toca los registros del VI (emulados) y llama a otras no es de bajo nivel: __osViInit deja
        // en 1 la cuenta de retrazos y, vacia, Wave Race 64 no recibia ni un VBlank
        auto isViRegister = [](uint32_t insn) { return (insn >> 26) == 15u && (insn & 0xFFFFu) == 0xA440u; };
        // Lo mismo con la lectura suelta del cartucho (__osPiRawReadIo: mira PI_STATUS y lee desde osRomBase, 0x80000308):
        // vacia, __osInitialize_common se queda con basura como velocidad del reloj
        // Y con las DMA al PIF y al RSP (__osSiRawStartDma, __osSpRawStartDma), tambien emuladas: vacias, quien llama a
        // osContInit espera para siempre la interrupcion del SI y las tareas llegan en blanco (Beetle Adventure Racing)
        // Y con los registros del comando del RDP (osDpSetNextBuffer, 0xA410): el runtime ejecuta la lista que le entrega la CPU.
        // Vacia, Killer Instinct Gold nunca dibujaba (su planificador espera el aviso del RDP tras enviar cada lista)
        bool hardware = false, beyondVi = false, calls = false, romBase = false, beyondPi = false, beyondDma = false, beyondDp = false, beyondAi = false, beyondSpMem = false;
        auto note = [&](uint32_t insn) {
            if (!isHardware(insn)) return;
            hardware = true;
            beyondVi = beyondVi || !isViRegister(insn);
            beyondPi = beyondPi || !((insn >> 26) == 15u && (insn & 0xFFFFu) == 0xA460u);
            beyondDma = beyondDma || !((insn >> 26) == 15u && ((insn & 0xFFFFu) == 0xA480u || (insn & 0xFFFFu) == 0xA404u));
            beyondDp = beyondDp || !((insn >> 26) == 15u && (insn & 0xFFFFu) == 0xA410u);
            // La longitud pendiente del audio (AI_LEN) tambien esta emulada: la rutina que arma cada cuadro de sonido la lee
            // para saber cuanto producir. Vacia, Conker no enviaba ni una tarea de audio
            beyondAi = beyondAi || !((insn >> 26) == 15u && (insn & 0xFFFFu) == 0xA450u);
            // La memoria del RSP (DMEM y la primera palabra de IMEM) tambien esta emulada: ahi mira el juego lo que dejo el
            // IPL3. Vacias, las pruebas antipirateria de Cruis'n World y F-Zero X fallaban y el juego se quedaba clavado
            beyondSpMem = beyondSpMem || !((insn >> 26) == 15u && (insn & 0xFFFFu) == 0xA400u);
        };
        for (uint32_t i = 0, farthest = 0; i < 0x800u && start + i * 4ull + 8 <= rom.size(); ++i)
        {
            const uint32_t insn = word(start + i * 4ull), op = insn >> 26, rs = (insn >> 21) & 31u;
            // `lui $at, 0xBFF0` seguido de `mtc1 $at, $fN` es la mitad alta de un double (-1.0) o un float negativo
            // (0xBF80 = -1.0f), no una direccion de perifericos: guLookAtF de NHL Breakaway '99 quedaba vacia y la
            // matriz de vista salia sin calcular (pantalla negra)
            const uint32_t nextInsn = word(start + (i + 1u) * 4ull);
            const bool floatConstant = op == 15u && (insn & 0xFFFFu) >= 0xBF00u && (insn & 0xFFFFu) <= 0xBFFFu &&
                                       (nextInsn >> 26) == 17u && ((nextInsn >> 21) & 31u) == 4u && ((nextInsn >> 16) & 31u) == ((insn >> 16) & 31u);
            if (!floatConstant) note(insn);
            calls = calls || op == 3u;
            romBase = romBase || (op == 35u && (insn & 0xFFFFu) == 0x0308u) ||  // lw ?, osRomBase
                      (op == 15u && (insn & 0xFFFFu) == 0xB000u);  // o el cartucho directamente (Diddy Kong Racing)
            const bool branch = op == 1u || (op >= 4u && op <= 7u) || (op >= 20u && op <= 23u) || (op == 17u && rs == 8u);
            const int32_t offset = static_cast<int16_t>(insn & 0xFFFFu);
            if (branch && offset > 0) farthest = (std::max)(farthest, i + 1u + static_cast<uint32_t>(offset));
            // Tambien acaba en un salto incondicional hacia atras (bcopy): sin esto se seguia leyendo la funcion siguiente
            // y, si esa tocaba el hardware, bcopy quedaba vacia (Command & Conquer enviaba sus tareas en blanco)
            const bool loopsBack = (insn >> 16) == 0x1000u && offset < 0;
            if ((op == 2u || loopsBack || (op == 0u && (insn & 63u) == 8u)) && farthest <= i + 1u)
            {
                note(word(start + (i + 1u) * 4ull));
                const bool emulated = (!beyondVi && calls) || (!beyondPi && romBase) || (!beyondDma && calls) || (!beyondDp && calls) || (!beyondAi && calls) || !beyondSpMem;
                return hardware && !emulated ? 2 : 1;
            }
        }
        return 0;
    }

    std::string sanitizeIdentifier(const std::string& input)
    {
        std::string result;
        result.reserve(input.size());
        for (char c : input)
        {
            if (std::isalnum(static_cast<unsigned char>(c)))
            {
                result.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
            }
        }
        if (result.empty())
            result = "game";
        return result;
    }

    std::string replaceGameId(const std::string& templateContent, const std::string& safePackage)
    {
        std::string result = templateContent;
        std::string placeholder = "com.n64recomp.port";
        size_t pos = 0;
        while ((pos = result.find(placeholder, pos)) != std::string::npos)
        {
            result.replace(pos, placeholder.size(), safePackage);
            pos += safePackage.size();
        }
        return result;
    }

    bool updateGradleFiles(const std::string& androidOutDir, const std::string& safeGameId,
                           std::vector<std::string>& logs)
    {
        std::string package = "com.n64recomp." + safeGameId;

        {
            std::filesystem::path outPath = std::filesystem::path(androidOutDir) / "settings.gradle";
            std::ifstream in(outPath);
            if (!in.is_open())
            {
                logs.push_back("ERROR: No se pudo abrir settings.gradle para actualizar");
                return false;
            }
            std::stringstream ss;
            ss << in.rdbuf();
            std::string content = ss.str();
            in.close();

            std::ofstream outFile(outPath, std::ios::trunc);
            if (!outFile.is_open())
            {
                logs.push_back("ERROR: No se pudo escribir settings.gradle");
                return false;
            }
            outFile << replaceGameId(content, package);
            outFile.close();
        }

        {
            std::filesystem::path outPath = std::filesystem::path(androidOutDir) / "app" / "build.gradle";
            std::ifstream in(outPath);
            if (!in.is_open())
            {
                logs.push_back("ERROR: No se pudo abrir app/build.gradle para actualizar");
                return false;
            }
            std::stringstream ss;
            ss << in.rdbuf();
            std::string content = ss.str();
            in.close();

            std::ofstream outFile(outPath, std::ios::trunc);
            if (!outFile.is_open())
            {
                logs.push_back("ERROR: No se pudo escribir app/build.gradle");
                return false;
            }
            outFile << replaceGameId(content, package);
            outFile.close();
        }

        return true;
    }

    // assets/game_logos/<GameID>.png: junto a las plantillas o en cualquier carpeta superior (la del proyecto cuando
    // la aplicacion se ejecuta desde build/Release); tambien vale una carpeta game_logos junto al ejecutable
    std::filesystem::path findGameLogo(const std::string& templateDir, const std::string& gameId)
    {
        if (gameId.empty() || !std::all_of(gameId.begin(), gameId.end(), [](unsigned char c) { return std::isalnum(c) != 0; }))
            return {};
        std::error_code ec;
        for (std::filesystem::path dir = std::filesystem::absolute(templateDir, ec); !dir.empty(); dir = dir.parent_path())
        {
            for (const std::filesystem::path& folder : { dir / "game_logos", dir / "assets" / "game_logos" })
            {
                const std::filesystem::path file = folder / (gameId + ".png");
                if (std::filesystem::is_regular_file(file, ec)) return file;
            }
            if (dir == dir.root_path()) break;
        }
        return {};
    }

    // Trucos del juego (mods/<GAMEID>/Trucos) dentro del APK, en assets/mods/. Android solo lista los archivos de una
    // carpeta de assets, asi que las subcarpetas pasan al nombre: <carpeta>__<archivo>
    void copyGameCheats(const std::string& templateDir, const std::string& gameId, const std::string& androidOutDir,
                        std::vector<std::string>& logs)
    {
        std::string id;
        for (const char c : gameId) if (std::isalnum(static_cast<unsigned char>(c))) id += c;
        const std::filesystem::path root = findModsRoot(templateDir);
        std::error_code ec;
        if (root.empty() || id.empty() || !std::filesystem::is_directory(root / id / "Trucos", ec)) return;
        const std::filesystem::path source = root / id / "Trucos";
        const std::filesystem::path assets = std::filesystem::path(androidOutDir) / "app" / "src" / "main" / "assets" / "mods";
        std::set<std::string> used;
        int copied = 0;
        for (const auto& entry : std::filesystem::recursive_directory_iterator(source, ec))
        {
            if (!entry.is_regular_file(ec)) continue;
            std::string name;
            for (const auto& part : entry.path().lexically_relative(source))
            {
                if (!name.empty()) name += "__";
                for (const wchar_t c : part.wstring())
                    name += (c < 128 && (std::isalnum(static_cast<int>(c)) || std::wcschr(L" ._-()[]", c))) ? static_cast<char>(c) : '_';
            }
            if (name.empty()) continue;
            if (name.front() == '.' || name.front() == '_') name.insert(0, "m");  // aapt omite esos nombres
            std::string unique = name;
            for (int n = 2; !used.insert(unique).second; ++n) unique = std::to_string(n) + "_" + name;
            std::filesystem::create_directories(assets, ec);
            if (std::filesystem::copy_file(entry.path(), assets / unique, std::filesystem::copy_options::overwrite_existing, ec)) ++copied;
            else logs.push_back("AVISO: no se pudo copiar el truco " + unique);
        }
        if (copied) logs.push_back("Trucos de mods/" + id + "/Trucos copiados a assets/mods: " + std::to_string(copied) + " archivos.");
    }

    // Icono adaptativo con el logo del juego. Sin logo (o si algo falla) el APK conserva el icono generico
    void addGameIcon(const std::string& templateDir, const std::string& androidOutDir, const std::string& gameId,
                     std::vector<std::string>& logs)
    {
        const std::filesystem::path logo = findGameLogo(templateDir, gameId);
        if (logo.empty())
        {
            logs.push_back("Icono: no hay assets/game_logos/" + gameId + ".png; se usa el icono generico");
            return;
        }
        unsigned char header[24] = {};
        {
            std::ifstream in(logo, std::ios::binary);
            in.read(reinterpret_cast<char*>(header), sizeof(header));
            static const unsigned char signature[8] = { 0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n' };
            if (!in || std::memcmp(header, signature, sizeof(signature)) != 0)
            {
                logs.push_back("ADVERTENCIA: " + logo.string() + " no es un PNG; se usa el icono generico");
                return;
            }
        }
        if (std::memcmp(header + 16, header + 20, 4) != 0)
            logs.push_back("ADVERTENCIA: el logo no es cuadrado y el icono se vera deformado: " + logo.string());

        const std::filesystem::path main = std::filesystem::path(androidOutDir) / "app" / "src" / "main";
        const std::filesystem::path res = main / "res";
        std::error_code ec;
        for (const char* folder : { "drawable-nodpi", "mipmap-anydpi-v26", "values" })
            std::filesystem::create_directories(res / folder, ec);
        std::filesystem::copy_file(logo, res / "drawable-nodpi" / "game_logo.png",
                                   std::filesystem::copy_options::overwrite_existing, ec);
        if (ec)
        {
            logs.push_back("ADVERTENCIA: no se pudo copiar el logo; se usa el icono generico");
            return;
        }
        // Android muestra los 72 dp centrales de los 108: con un margen del 13 % la imagen cubre toda la zona visible
        // y su circulo central del 90 % queda a la vista con cualquier forma de icono
        std::ofstream(res / "mipmap-anydpi-v26" / "ic_launcher.xml", std::ios::trunc)
            << "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n"
               "<adaptive-icon xmlns:android=\"http://schemas.android.com/apk/res/android\">\n"
               "    <background android:drawable=\"@color/ic_launcher_background\" />\n"
               "    <foreground>\n"
               "        <inset android:drawable=\"@drawable/game_logo\" android:inset=\"13%\" />\n"
               "    </foreground>\n"
               "</adaptive-icon>\n";
        std::ofstream(res / "values" / "ic_launcher_background.xml", std::ios::trunc)
            << "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n"
               "<resources>\n"
               "    <color name=\"ic_launcher_background\">#2B2D31</color>\n"
               "</resources>\n";

        const std::filesystem::path manifestPath = main / "AndroidManifest.xml";
        std::string manifest;
        {
            std::ifstream in(manifestPath, std::ios::binary);
            manifest.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
        }
        const size_t application = manifest.find("<application");
        if (application == std::string::npos)
        {
            logs.push_back("ADVERTENCIA: AndroidManifest.xml sin <application>; se usa el icono generico");
            return;
        }
        if (manifest.find("android:icon=") == std::string::npos)
        {
            manifest.insert(application + 12, "\n        android:icon=\"@mipmap/ic_launcher\""
                                              "\n        android:roundIcon=\"@mipmap/ic_launcher\"");
            std::ofstream(manifestPath, std::ios::binary | std::ios::trunc) << manifest;
        }
        logs.push_back("Icono del juego: " + logo.string());
    }

    bool updateManifestLabel(const std::string& androidOutDir, const std::string& title,
                             std::vector<std::string>& logs)
    {
        std::filesystem::path outPath = std::filesystem::path(androidOutDir) / "app" / "src" / "main" / "AndroidManifest.xml";
        std::ifstream in(outPath);
        if (!in.is_open())
        {
            logs.push_back("ERROR: No se pudo abrir AndroidManifest.xml para actualizar");
            return false;
        }
        std::stringstream ss;
        ss << in.rdbuf();
        std::string content = ss.str();
        in.close();

        // El titulo viene de la cabecera de la ROM y va a un atributo XML: sin escapar, un "&" (Command&Conquer)
        // rompe el manifiesto. Fuera tambien los bytes no ASCII (Shift-JIS) y un "@" o "?" inicial, que aapt toma
        // por una referencia a un recurso
        std::string safeLabel;
        for (const char c : title)
        {
            if (c < 0x20 || c > 0x7E || (safeLabel.empty() && (c == '@' || c == '?' || c == ' '))) continue;
            if (c == '&') safeLabel += "&amp;";
            else if (c == '<') safeLabel += "&lt;";
            else if (c == '>') safeLabel += "&gt;";
            else safeLabel += c == '"' ? '\'' : c;
        }
        if (safeLabel.empty()) safeLabel = "N64 Port";

        size_t labelPos = content.find("android:label=\"");
        if (labelPos != std::string::npos)
        {
            size_t valStart = labelPos + 15;
            size_t valEnd = content.find('"', valStart);
            if (valEnd != std::string::npos)
            {
                content.replace(valStart, valEnd - valStart, safeLabel);
                logs.push_back("AndroidManifest.xml: label actualizado a " + safeLabel);
            }
            else
            {
                logs.push_back("AndroidManifest.xml: no se encontro el cierre de android:label");
                return false;
            }
        }
        else
        {
            logs.push_back("AndroidManifest.xml: no se encontro android:label para actualizar");
            return false;
        }

        std::ofstream outFile(outPath, std::ios::trunc);
        if (!outFile.is_open())
        {
            logs.push_back("ERROR: No se pudo escribir AndroidManifest.xml");
            return false;
        }
        outFile << content;
        outFile.close();

        return true;
    }

    bool writeKeystoreProperties(
        const std::string& androidProjectDir,
        const std::string& keystorePath,
        const std::string& storePassword,
        const std::string& keyAlias,
        const std::string& keyPassword,
        std::vector<std::string>& logs)
    {
        std::string normalizedKeystore = keystorePath;
        std::replace(normalizedKeystore.begin(), normalizedKeystore.end(), '\\', '/');

        std::string props;
        props += "storeFile=" + normalizedKeystore + "\n";
        props += "storePassword=" + storePassword + "\n";
        props += "keyAlias=" + keyAlias + "\n";
        props += "keyPassword=" + keyPassword + "\n";

        std::filesystem::path ksPropPath = std::filesystem::path(androidProjectDir) / "keystore.properties";
        std::ofstream out(ksPropPath, std::ios::binary | std::ios::trunc);
        if (!out.is_open())
        {
            logs.push_back("ERROR: No se pudo escribir keystore.properties en: " + androidProjectDir);
            return false;
        }
        out << props;
        out.close();
        return true;
    }

    bool copyApk(const std::string& srcApk, const std::string& dstApk,
                 std::vector<std::string>& logs)
    {
        std::error_code ec;
        if (!std::filesystem::exists(srcApk, ec))
        {
            logs.push_back("ERROR: El APK generado no existe: " + srcApk);
            return false;
        }
        std::filesystem::create_directories(std::filesystem::path(dstApk).parent_path(), ec);
        std::filesystem::copy_file(srcApk, dstApk, std::filesystem::copy_options::overwrite_existing, ec);
        if (ec)
        {
            logs.push_back("ERROR: No se pudo copiar el APK a: " + dstApk);
            return false;
        }
        return true;
    }

    std::string findCachedGradleBat()
    {
        const char* gradleHome = std::getenv("GRADLE_USER_HOME");  // cache movida a otra unidad
        const char* userProfile = std::getenv("USERPROFILE");
        if ((!gradleHome || !*gradleHome) && !userProfile)
            return "";

        std::error_code ec;
        const std::filesystem::path home = gradleHome && *gradleHome ? std::filesystem::path(gradleHome)
                                                              : std::filesystem::path(userProfile) / ".gradle";
        std::filesystem::path distsDir = home / "wrapper" / "dists";
        if (!std::filesystem::exists(distsDir, ec))
            return "";

        std::string bestMatch;
        for (const auto& entry : std::filesystem::recursive_directory_iterator(distsDir, ec))
        {
            if (ec)
                break;
            if (entry.is_regular_file() && entry.path().filename() == "gradle.bat")
            {
                bestMatch = entry.path().string();
if (bestMatch.find("gradle-8.") != std::string::npos)
return bestMatch;
}
}
return bestMatch;
}

    // Avance de la compilacion: las tareas que Gradle anuncia y, durante la parte larga, los .o que va dejando ninja
    class GradleProgress
    {
    public:
        GradleProgress(const std::filesystem::path& project, TaskProgress* task)
            : task_(task), objects_(project / "app" / ".cxx"), start_(std::filesystem::file_time_type::clock::now())
        {
            if (!task_) return;
            const std::filesystem::path cpp = project / "app" / "src" / "main" / "cpp";
            std::error_code ec;
            for (const auto& entry : std::filesystem::directory_iterator(cpp, ec)) expected_ += entry.path().extension() == ".cpp";
            for (const auto& entry : std::filesystem::directory_iterator(cpp / "recomp", ec)) expected_ += entry.path().extension() == ".c";
            ++expected_;  // android_native_app_glue.c
            task_->step("Iniciando Gradle", 0.0f, 0.05f);
        }

        void line(const std::string& text)
        {
            const std::string prefix = "> Task :app:";
            if (!task_ || text.rfind(prefix, 0) != 0) return;
            const std::string name = text.substr(prefix.size(), text.find_first_of(" [", prefix.size()) - prefix.size());
            auto starts = [&](const char* value) { return name.rfind(value, 0) == 0; };
            if (starts("configureCMake")) enter(1, "Configurando CMake", 0.07f, 0.1f);
            else if (starts("buildCMake")) enter(2, "Compilando el código nativo", 0.1f, 0.9f);
            else if (starts("merge") && name.find("NativeLibs") != std::string::npos) enter(3, "Reuniendo las bibliotecas", 0.9f, 0.92f);
            else if (starts("strip")) enter(4, "Reduciendo la biblioteca nativa", 0.92f, 0.94f);
            else if (name == "packageDebug" || name == "packageRelease") enter(5, "Empaquetando y firmando el APK", 0.94f, 0.99f);
            else if (starts("assemble")) enter(6, "Terminando", 0.99f, 1.0f);
            else if (phase_ == 0) enter(0, "Preparando el proyecto (" + name + ")", 0.05f, 0.07f);
        }

        void poll()
        {
            if (!task_ || phase_ > 2 || GetTickCount64() < nextCount_) return;
            nextCount_ = GetTickCount64() + 1000;
            size_t built = 0;
            std::error_code ec;
            for (std::filesystem::recursive_directory_iterator it(objects_, ec), end; !ec && it != end; it.increment(ec))
            {
                std::error_code timeEc;
                if (it->path().extension() != ".o" || it->path().string().find("n64recomp_port.dir") == std::string::npos) continue;
                const auto written = std::filesystem::last_write_time(it->path(), timeEc);
                built += !timeEc && written >= start_;
            }
            if (!built || !expected_) return;
            enter(2, "Compilando el código nativo", 0.1f, 0.9f);
            task_->describe("Compilando el código nativo (" + std::to_string(built) + " de " + std::to_string(expected_) + " archivos)");
            task_->advance(static_cast<double>(built) / static_cast<double>(expected_));
        }

    private:
        void enter(int phase, const std::string& text, float from, float to)
        {
            if (phase < phase_ || (phase == phase_ && phase != 0)) return;
            phase_ = phase;
            task_->step(text, from, to);
        }

        TaskProgress* task_;
        std::filesystem::path objects_;
        std::filesystem::file_time_type start_;
        size_t expected_ = 0;
        int phase_ = 0;
        ULONGLONG nextCount_ = 0;
    };
}

std::string findGradleBat() { return findCachedGradleBat(); }

std::filesystem::path findOpenXrDir(const std::string& startDir)
{
    std::error_code ec;
    for (std::filesystem::path dir = std::filesystem::absolute(startDir, ec); !dir.empty(); dir = dir.parent_path())
    {
        const std::filesystem::path candidate = dir / "third_party" / "openxr";
        if (std::filesystem::is_regular_file(candidate / "include" / "openxr" / "openxr.h", ec) &&
            std::filesystem::is_regular_file(candidate / "lib" / "arm64-v8a" / "libopenxr_loader.so", ec))
            return candidate;
        if (dir == dir.root_path()) break;
    }
    return {};
}

std::filesystem::path findGameLogoFile(const std::string& startDir, const std::string& gameId)
{
    return findGameLogo(startDir, gameId);
}

// ---- Windows (.exe): estructura del proyecto CMake -------------------------------------------------
namespace
{
    // PNG redimensionado a size x size (WIC), para el icono del .exe
    bool pngResized(IWICImagingFactory* factory, IWICBitmapSource* source, UINT size, std::vector<uint8_t>& png)
    {
        IWICBitmapScaler* scaler = nullptr;
        IWICFormatConverter* converter = nullptr;
        IStream* stream = nullptr;
        IWICBitmapEncoder* encoder = nullptr;
        IWICBitmapFrameEncode* frame = nullptr;
        IPropertyBag2* props = nullptr;
        bool ok = false;
        do
        {
            if (FAILED(factory->CreateBitmapScaler(&scaler)) || FAILED(scaler->Initialize(source, size, size, WICBitmapInterpolationModeFant))) break;
            if (FAILED(factory->CreateFormatConverter(&converter)) ||
                FAILED(converter->Initialize(scaler, GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom))) break;
            if (FAILED(CreateStreamOnHGlobal(nullptr, TRUE, &stream))) break;
            if (FAILED(factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder)) || FAILED(encoder->Initialize(stream, WICBitmapEncoderNoCache))) break;
            if (FAILED(encoder->CreateNewFrame(&frame, &props)) || FAILED(frame->Initialize(props))) break;
            WICPixelFormatGUID format = GUID_WICPixelFormat32bppBGRA;
            if (FAILED(frame->SetSize(size, size)) || FAILED(frame->SetPixelFormat(&format))) break;
            if (FAILED(frame->WriteSource(converter, nullptr)) || FAILED(frame->Commit()) || FAILED(encoder->Commit())) break;
            HGLOBAL memory = nullptr;
            if (FAILED(GetHGlobalFromStream(stream, &memory))) break;
            const SIZE_T bytes = GlobalSize(memory);
            const void* data = GlobalLock(memory);
            if (!data) break;
            png.assign(static_cast<const uint8_t*>(data), static_cast<const uint8_t*>(data) + bytes);
            GlobalUnlock(memory);
            ok = true;
        } while (false);
        if (props) props->Release();
        if (frame) frame->Release();
        if (encoder) encoder->Release();
        if (stream) stream->Release();
        if (converter) converter->Release();
        if (scaler) scaler->Release();
        return ok;
    }

    // game.ico (con imagenes PNG de 256, 48, 32 y 16) y game.rc a partir de assets/game_logos/<ID>.png
    bool writeGameIcon(const std::filesystem::path& logo, const std::filesystem::path& projectDir, std::vector<std::string>& logs)
    {
        const HRESULT init = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        std::vector<std::vector<uint8_t>> images;
        const UINT sizes[] = { 256, 48, 32, 16 };
        {
            IWICImagingFactory* factory = nullptr;
            IWICBitmapDecoder* decoder = nullptr;
            IWICBitmapFrameDecode* source = nullptr;
            if (SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory))) &&
                SUCCEEDED(factory->CreateDecoderFromFilename(logo.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &decoder)) &&
                SUCCEEDED(decoder->GetFrame(0, &source)))
            {
                for (UINT size : sizes)
                {
                    std::vector<uint8_t> png;
                    if (pngResized(factory, source, size, png)) images.push_back(std::move(png));
                    else images.emplace_back();
                }
            }
            if (source) source->Release();
            if (decoder) decoder->Release();
            if (factory) factory->Release();
        }
        if (init == S_OK || init == S_FALSE) CoUninitialize();
        std::vector<size_t> valid;
        for (size_t i = 0; i < images.size(); ++i) if (!images[i].empty()) valid.push_back(i);
        if (valid.empty())
        {
            logs.push_back("ADVERTENCIA: No se pudo leer el icono " + logo.string() + ": el .exe llevara el icono por defecto.");
            return false;
        }
        std::vector<uint8_t> ico;
        auto put16 = [&ico](uint16_t v) { ico.push_back((uint8_t)v); ico.push_back((uint8_t)(v >> 8)); };
        auto put32 = [&ico](uint32_t v) { for (int b = 0; b < 4; ++b) ico.push_back((uint8_t)(v >> (8 * b))); };
        put16(0); put16(1); put16((uint16_t)valid.size());
        uint32_t offset = 6 + 16 * (uint32_t)valid.size();
        for (size_t i : valid)
        {
            const uint8_t dim = sizes[i] >= 256 ? 0 : (uint8_t)sizes[i];
            ico.push_back(dim); ico.push_back(dim); ico.push_back(0); ico.push_back(0);
            put16(1); put16(32);
            put32((uint32_t)images[i].size()); put32(offset);
            offset += (uint32_t)images[i].size();
        }
        for (size_t i : valid) ico.insert(ico.end(), images[i].begin(), images[i].end());
        std::ofstream(projectDir / "game.ico", std::ios::binary).write(reinterpret_cast<const char*>(ico.data()), (std::streamsize)ico.size());
        std::ofstream(projectDir / "game.rc") << "1 ICON \"game.ico\"\n";
        logs.push_back("Icono del juego: " + logo.string());
        return true;
    }

    // Del proyecto con estructura de Android (la que genera exportAndroidProject) al de Windows: src/, assets/ y
    // CMakeLists.txt. Es el mismo motor: solo cambian la plantilla de CMake y la capa de plataforma (templates/windows)
    static std::vector<std::string> g_selectedHdTextures;
}
void setSelectedHdTextures(const std::vector<std::string>& packs) { g_selectedHdTextures = packs; }
namespace {
bool finalizeWindowsProject(const std::string& templateDir, const std::string& projectDir, const RomHeader& header, std::vector<std::string>& logs)
    {
        namespace fs = std::filesystem;
        std::error_code ec;
        const fs::path out(projectDir), cpp = out / "app" / "src" / "main" / "cpp", assets = out / "app" / "src" / "main" / "assets";
        const fs::path overlay = fs::path(templateDir).parent_path() / "windows";
        fs::create_directories(out / "src", ec);
        for (const auto& entry : fs::directory_iterator(cpp, ec))
        {
            const std::string name = entry.path().filename().string();
            if (name == "CMakeLists.txt") continue;  // el de Android: el de Windows va en la raiz
            fs::rename(entry.path(), out / "src" / name, ec);
            if (ec)  // un antivirus o el indexador pueden tener la carpeta abierta: se copia y se borra el original
            {
                std::error_code copyEc;
                fs::copy(entry.path(), out / "src" / name, fs::copy_options::recursive | fs::copy_options::overwrite_existing, copyEc);
                if (copyEc) { logs.push_back("ERROR: No se pudo mover " + name + ": " + ec.message()); return false; }
                fs::remove_all(entry.path(), copyEc);
                ec.clear();
            }
        }
        fs::rename(assets, out / "assets", ec);
        if (ec) { logs.push_back("ERROR: No se pudo mover assets: " + ec.message()); return false; }
        for (const char* name : { "app", "gradle", "gradlew", "gradlew.bat", "build.gradle", "settings.gradle", "gradle.properties",
                                  "local.properties", "keystore.properties", "LEEME.md" })
            fs::remove_all(out / name, ec);
        fs::copy_file(overlay / "CMakeLists.txt", out / "CMakeLists.txt", fs::copy_options::overwrite_existing, ec);
        if (ec) { logs.push_back("ERROR: No se pudo copiar CMakeLists.txt de Windows: " + ec.message()); return false; }
        fs::copy(overlay / "compat", out / "src" / "compat", fs::copy_options::recursive | fs::copy_options::overwrite_existing, ec);
        if (ec) { logs.push_back("ERROR: No se pudo copiar la capa de compatibilidad: " + ec.message()); return false; }
        if (fs::exists(overlay / "imgui", ec)) fs::copy(overlay / "imgui", out / "src" / "imgui", fs::copy_options::recursive | fs::copy_options::overwrite_existing, ec);
        for (const char* name : { "win_platform.cpp", "win_main.inc", "dualsense_hid.h", "dualsense_hid.cpp", "imgui_menu.inc" })
        {
        }
        for (const char* name : { "win_platform.cpp", "win_main.inc", "dualsense_hid.h", "dualsense_hid.cpp", "imgui_menu.inc" })
        {
            fs::copy_file(overlay / name, out / "src" / name, fs::copy_options::overwrite_existing, ec);
            if (ec) { logs.push_back(std::string("ERROR: No se pudo copiar ") + name + ": " + ec.message()); return false; }
        }
        const fs::path hdModsDir = findModsRoot(templateDir) / header.gameId / "Texturas";
        if (fs::exists(hdModsDir, ec) && !g_selectedHdTextures.empty()) {
            const fs::path dstHd = out / "assets" / "hires_texture";
            fs::create_directories(dstHd, ec);
            int hdCount = 0;
            for (const std::string& packName : g_selectedHdTextures) {
                const fs::path packDir = hdModsDir / packName;
                if (!fs::exists(packDir, ec)) continue;
                for (const auto& entry : fs::recursive_directory_iterator(packDir, ec)) {
                    if (!entry.is_regular_file()) continue;
                    std::string ext = entry.path().extension().string();
                    for (char& ch : ext) ch = (char)std::tolower((unsigned char)ch);
                    if (ext == ".png" || ext == ".bmp" || ext == ".jpg") {
                        fs::copy_file(entry.path(), dstHd / entry.path().filename(), fs::copy_options::overwrite_existing, ec);
                        ++hdCount;
                    }
                }
            }
            if (hdCount > 0) logs.push_back("Texturas HD incluidas en el port (" + std::to_string(g_selectedHdTextures.size()) + " pack(s)): " + std::to_string(hdCount) + " archivos.");
        }
        const fs::path logo = findGameLogo(templateDir, header.gameId);
        if (!logo.empty()) writeGameIcon(logo, out, logs);
        else logs.push_back("Sin assets/game_logos/" + header.gameId + ".png: el .exe llevara el icono por defecto.");
        logs.push_back("Proyecto Windows (CMake + MSVC) generado en: " + projectDir);
        return true;
    }
}

bool exportAndroidProject(
const std::string& templateDir,
const std::string& recompOutputDir,
const std::string& androidOutDir,
const RomHeader& header,
std::vector<std::string>& logs,
TaskProgress* task,
ExportCoverage* coverage,
ExportTarget target)
{
logs.clear();
    // Punto de control entre pasos: informa del siguiente o abandona si se ha cancelado
    const auto next = [&](const char* text, float from, float to) {
        if (taskCancelled(task)) { logs.push_back("Exportacion cancelada."); return false; }
        taskStep(task, text, from, to);
        return true;
    };
std::error_code ec;
if (!std::filesystem::exists(templateDir, ec))
{
logs.push_back("ERROR: La plantilla no existe: " + templateDir);
return false;
}
if (!std::filesystem::exists(recompOutputDir, ec))
{
logs.push_back("ERROR: El directorio de recompilacion no existe: " + recompOutputDir);
return false;
}
logs.push_back("Validando directorios de entrada");
{
    std::ostringstream boot;
    boot << "Arranque: CIC " << (header.cic ? std::to_string(header.cic) : std::string("desconocido"))
         << "; el runtime cargara el segmento principal en 0x"
         << std::hex << std::uppercase << header.loadAddress << " (cabecera 0x" << header.entryPoint << ")";
    logs.push_back(boot.str());
}
if (!next("Copiando la plantilla Android", 0.0f, 0.1f)) return false;
std::filesystem::remove_all(androidOutDir, ec);
if (ec)
{
logs.push_back("ERROR: No se pudo eliminar el directorio de salida previo: " + androidOutDir);
return false;
}
if (!copyDirectoryRecursive(templateDir, androidOutDir, logs))
return false;
logs.push_back("Copiando plantilla a: " + androidOutDir);
if (target == ExportTarget::Quest)
{
    // Meta Quest: la plantilla de Android mas lo que cambia (manifiesto, bucle OpenXR) y el cargador de OpenXR
    const std::filesystem::path questTemplate = std::filesystem::path(templateDir).parent_path() / "quest_openxr";
    const std::filesystem::path openxr = findOpenXrDir(templateDir);
    if (!std::filesystem::is_directory(questTemplate, ec))
    {
        logs.push_back("ERROR: Falta la plantilla de Meta Quest: " + questTemplate.string());
        return false;
    }
    if (openxr.empty())
    {
        logs.push_back("ERROR: Falta third_party/openxr (OpenXR de Khronos): ejecuta python scripts/preparar_openxr.py");
        return false;
    }
    if (!copyDirectoryRecursive(questTemplate.string(), androidOutDir, logs)) return false;
    const std::filesystem::path out(androidOutDir);
    std::filesystem::create_directories(out / "app" / "src" / "main" / "cpp" / "openxr", ec);
    std::filesystem::create_directories(out / "app" / "src" / "main" / "jniLibs" / "arm64-v8a", ec);
    std::filesystem::copy(openxr / "include", out / "app" / "src" / "main" / "cpp" / "openxr" / "include",
                          std::filesystem::copy_options::recursive | std::filesystem::copy_options::overwrite_existing, ec);
    if (ec) { logs.push_back("ERROR: No se pudo copiar las cabeceras de OpenXR: " + ec.message()); return false; }
    std::filesystem::copy_file(openxr / "lib" / "arm64-v8a" / "libopenxr_loader.so",
                               out / "app" / "src" / "main" / "jniLibs" / "arm64-v8a" / "libopenxr_loader.so",
                               std::filesystem::copy_options::overwrite_existing, ec);
    if (ec) { logs.push_back("ERROR: No se pudo copiar el cargador de OpenXR: " + ec.message()); return false; }
    std::filesystem::copy_file(openxr / "LICENSE", out / "OpenXR-LICENSE.txt", std::filesystem::copy_options::overwrite_existing, ec);
    logs.push_back("Destino Meta Quest (OpenXR): plantilla " + questTemplate.string() + " y cargador de " + openxr.string());
}
if (target == ExportTarget::Windows)
{
    const std::filesystem::path windowsTemplate = std::filesystem::path(templateDir).parent_path() / "windows";
    if (!std::filesystem::exists(windowsTemplate / "CMakeLists.txt", ec) || !std::filesystem::exists(windowsTemplate / "win_platform.cpp", ec))
    {
        logs.push_back("ERROR: Falta la plantilla de Windows: " + windowsTemplate.string());
        return false;
    }
    logs.push_back("Destino Windows (.exe): plantilla " + windowsTemplate.string());
}
if (!next("Analizando las rutinas del sistema", 0.1f, 0.15f)) return false;
int copiedCount = 0;
    std::set<std::string> osBlocks;  // bloques comprimidos que contienen libultra
    {
        std::filesystem::path image = std::filesystem::path(recompOutputDir) / "recomp_rom.z64";
        if (std::filesystem::exists(image, ec))
        {
            std::ifstream in(image, std::ios::binary);
            const std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
            osBlocks = libultraBlocks(std::filesystem::path(recompOutputDir) / "symbols.toml", bytes);
        }
    }
    std::vector<std::pair<uint32_t, std::string>> taskSwitchEntries;  // cambios de proceso del motor: tambien los toma el interprete por la tabla
    bool guestSetjmpFound = false;  // findGuestSetjmp reconocio un setjmp/longjmp
    bool createThreadHooked = false;  // osCreateThread engancho en el codigo recompilado
    bool hasThreadScheduler = false;  // se engancho osStartThread: el runtime planifica los hilos por prioridad
    {
        std::filesystem::path recompDir = std::filesystem::path(androidOutDir) / "app" / "src" / "main" / "cpp" / "recomp";
std::filesystem::create_directories(recompDir, ec);
if (ec)
{
logs.push_back("ERROR: No se pudo crear el directorio recomp: " + recompDir.string());
return false;
}
if (!next("Adaptando el código C recompilado", 0.15f, 0.7f)) return false;
std::map<std::string, std::string> guards;
StaticCoro staticCoro;  // cambio de proceso propio del motor (Acclaim)
std::map<std::string, int> setjmps, longjmps, swaps, restarts;
findGuestSetjmp(recompOutputDir, setjmps, longjmps, swaps, restarts);
guestSetjmpFound = !setjmps.empty();
{
    std::filesystem::path image = std::filesystem::path(recompOutputDir) / "recomp_rom.z64";
    if (!std::filesystem::exists(image, ec)) image = std::filesystem::path(recompOutputDir) / "normalized.z64";
    std::ifstream in(image, std::ios::binary);
    const std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    guards = overlayGuards(std::filesystem::path(recompOutputDir) / "symbols.toml", bytes, header.loadAddress);
    staticCoro = findStaticTaskSwitch(recompOutputDir, readRomSections(std::filesystem::path(recompOutputDir) / "symbols.toml"), bytes, !guestSetjmpFound);
}
// El longjmp del motor se recompila como una funcion normal: lleva la entrada de n64_longjmp, y el cambio (interpretado) lo usa
if (!staticCoro.switches.empty())
    for (const auto& name : staticCoro.recompiled) longjmps[name] = static_cast<int>(staticCoro.longjmps[name]);
const bool fullFpu = usesFullFpuRegisters(recompOutputDir);
if (fullFpu) logs.push_back("FPU con 32 registros independientes (FR=1)");
StackSwitches stack = findStackSwitches(recompOutputDir);
// Un setjmp y un longjmp de libultra tambien guardan y cargan $sp y $ra en los mismos sitios: ya tienen su tratamiento y el
// de cambio de tarea los rompia (Mario Party, Bomberman 64, F-Zero X se cerraban al primer longjmp)
for (const auto& found : longjmps) stack.raSwaps.erase(found.first);
for (const auto& found : setjmps) stack.savers.erase(found.first);
for (const auto& found : staticCoro.definedSwitches) stack.savers.erase(found);
const GreenTasks green = findGreenTasks(recompOutputDir);
if (!green.runner.empty()) logs.push_back("Tareas cooperativas del juego: arranque " + green.runner + ", epilogo " + green.epilogue + ", reanudacion " + green.resume);
const std::set<std::string> spawns = (!setjmps.empty() && !longjmps.empty()) ? findStackSpawns(recompOutputDir) : std::set<std::string>();
for (const auto& found : spawns) logs.push_back("Arranque de proceso en pila nueva del juego: " + found);
StackEscapes escapeInfo = findStackEscapes(recompOutputDir);
for (const auto& found : stack.raSwaps) escapeInfo.escapes.erase(found);  // restaurar una tarea no es salir de un proceso
for (const auto& found : escapeInfo.escapes) logs.push_back("Salida de proceso del juego: " + found);
for (const auto& found : escapeInfo.marks) logs.push_back("Marca de salida de proceso del juego: " + found);
for (const auto& found : stack.switches) logs.push_back("Cambio de tarea del juego: " + found);
for (const auto& found : stack.raSwaps) logs.push_back("Cambio de proceso del juego (vuelve con jr $ra): " + found);
const std::regex stackStore(R"(// 0x[0-9A-F]+: sw\s+\$sp, \S+\(\$(?!sp)\w+\))"), stackLoad(R"(// 0x[0-9A-F]+: lw\s+\$sp, \S+\(\$(?!sp)\w+\))"),
    stackJump(R"(// 0x[0-9A-F]+: jr\s+\$(?!ra)\w+)");
const std::set<std::string> coroStarts = (!setjmps.empty() && !longjmps.empty()) ? findCoroStarts(recompOutputDir, setjmps) : std::set<std::string>();
for (const auto& name : coroStarts) logs.push_back("Arranque de corrutina en la misma pila: " + name);
for (const auto& found : setjmps) logs.push_back("setjmp del juego: " + found.first);
for (const auto& found : longjmps) logs.push_back("longjmp del juego: " + found.first);
for (const auto& found : restarts) logs.push_back("Reinicio de proceso del juego: " + found.first);
for (const auto& found : swaps) logs.push_back("Cambio de proceso del juego (guarda en $a1, carga de $a0): " + found.first);
// Enlazador en ejecucion de Rare (Jet Force Gemini, Mickey's Speedway USA): las llamadas a un modulo sin cargar van a
// una funcion que busca el modulo segun desde donde la llaman (`addiu $t5, $ra, -8`). El codigo recompilado no rellena
// $ra: se escribe antes de cada llamada a esas funciones
const std::set<std::string> callerReaders = findCallerReaders(recompOutputDir);
for (const auto& name : callerReaders) logs.push_back("Funcion que mira quien la llama: " + name);
size_t sourceCount = 0, sourceIndex = 0;
for (const auto& entry : std::filesystem::directory_iterator(recompOutputDir, ec)) sourceCount += entry.path().extension() == ".c";
for (const auto& entry : std::filesystem::directory_iterator(recompOutputDir, ec))
{
if (taskCancelled(task)) { logs.push_back("Exportacion cancelada."); return false; }
if (entry.path().extension() == ".c" && sourceCount)
    taskAdvance(task, static_cast<double>(sourceIndex++) / static_cast<double>(sourceCount));
if (ec)
{
logs.push_back("ERROR: No se pudo recorrer el directorio de recompilacion");
return false;
}
if (!entry.is_regular_file())
continue;
std::string fname = entry.path().filename().string();
bool isC = (fname.rfind("funcs_", 0) == 0 && fname.size() > 2 && fname.substr(fname.size() - 2) == ".c");
bool isHeader = (fname == "funcs.h" || fname == "recomp_overlays.inl");
if (isC || isHeader)
{
std::filesystem::path targetPath = recompDir / fname;
std::filesystem::copy_file(entry.path(), targetPath,
std::filesystem::copy_options::overwrite_existing, ec);
if (ec)
{
logs.push_back("ERROR: No se pudo copiar el archivo: " + fname);
return false;
}
            // Convertir escrituras MEM_W/H/B(...) = expr; a llamadas n64_mem_write* seguras para MMIO
            if (isC)
            {
                std::ifstream inC(targetPath);
                std::string lineC;
                std::vector<std::string> patchedLines;
                std::set<std::string> jumpVariables;
                bool inSwitch = false, inSaver = false, switchJump = false, inRaSwap = false, raJump = false;
                std::string switchHook, afterLine;  // afterLine: linea aparte, para no estorbar a las conversiones de abajo
                std::string greenIn;  // funcion actual, para los ganchos de las tareas cooperativas
                std::string coroIn;   // funcion actual si arranca una corrutina (coroStarts)
                bool needsCoro = !green.runner.empty() || !setjmps.empty() || !swaps.empty() || !spawns.empty() || !stack.switches.empty() || !stack.raSwaps.empty() || !escapeInfo.escapes.empty() || (!staticCoro.switches.empty() && !staticCoro.recompiled.empty());
                uint32_t lastJal = 0;
                // `div` / `divu` con divisor 0: la CPU no se detiene (LO = -1 o 1, HI = dividendo) y el compilador del juego comprueba
                // el divisor despues (`bne rt, zero; break 7`); el division del PC si lo hacia, y cerraba el hilo del juego (NHL Breakaway)
                static const std::regex divSigned(R"(lo = S32\(S64\(S32\((ctx->r\d+|0)\)\) / S64\(S32\((ctx->r\d+|0)\)\)\); hi = S32\(S64\(S32\(\1\)\) % S64\(S32\(\2\)\)\);)"),
                    divUnsigned(R"(lo = S32\(U32\((ctx->r\d+|0)\) / U32\((ctx->r\d+|0)\)\); hi = S32\(U32\(\1\) % U32\(\2\)\);)");
                while (std::getline(inC, lineC))
                {
                    // `cfc1` del registro de control lleva ademas el resultado de la ultima comparacion (bit 23): Rally Challenge
                    // combina asi las comparaciones de su prueba de visibilidad y sin el bit no dibujaba ni la pista ni el coche
                    if (const size_t cfc = lineC.find("= get_cop1_cs();"); cfc != std::string::npos)
                        lineC.replace(cfc, 16, "= (get_cop1_cs() | (c1cs ? 0x800000u : 0u));");
                    if (lineC.find("lo = S32(") != std::string::npos && lineC.find(" / ") != std::string::npos)
                    {
                        lineC = std::regex_replace(lineC, divSigned, "if (S32($2) != 0) { lo = S32(S64(S32($1)) / S64(S32($2))); hi = S32(S64(S32($1)) % S64(S32($2))); } else { lo = S32($1) < 0 ? 1 : -1; hi = S32($1); }");
                        lineC = std::regex_replace(lineC, divUnsigned, "if (U32($2) != 0) { lo = S32(U32($1) / U32($2)); hi = S32(U32($1) % U32($2)); } else { lo = -1; hi = S32(U32($1)); }");
                    }
                    if (!callerReaders.empty())
                    {
                        const size_t jal = lineC.find(": jal ");
                        const size_t text = lineC.find_first_not_of(" \t");
                        if (jal != std::string::npos && jal >= 10 && lineC.compare(jal - 10, 2, "0x") == 0)
                            lastJal = static_cast<uint32_t>(std::strtoul(lineC.c_str() + jal - 10, nullptr, 16));
                        else if (lastJal && text != std::string::npos)
                            for (const auto& name : callerReaders)
                                if (lineC.compare(text, name.size(), name) == 0 && lineC.compare(text + name.size(), 13, "(rdram, ctx);") == 0)
                                {
                                    char set[48];
                                    std::snprintf(set, sizeof(set), "ctx->r31 = (int32_t)0x%08Xu; ", lastJal + 8u);
                                    lineC.insert(text, set);
                                    lastJal = 0;
                                    break;
                                }
                    }
                                        size_t fnTag = lineC.find("void func_");
                    if (fnTag != std::string::npos && lineC.find("(uint8_t* rdram, recomp_context* ctx) {") != std::string::npos && fnTag + 18 <= lineC.size())
                    {
                        std::string hexAddr = lineC.substr(fnTag + 10, 8);
                        // Una llamada directa puede caer en codigo que el juego ha cargado encima (N64_STALE, recomp.h)
                        lineC += " if (N64_STALE(0x" + hexAddr + "u)) { n64_interp_call(rdram, ctx, 0x" + hexAddr + "u); return; }";
                        lineC += " n64_trace_func(0x" + hexAddr + "u);";
                        const std::string name = lineC.substr(fnTag + 5, lineC.find('(', fnTag) - fnTag - 5);
                        const auto guard = guards.find(name);
                        if (guard != guards.end()) lineC += guard->second;
                        const auto jump = longjmps.find(name);
                        if (jump != longjmps.end())
                            lineC += " if (n64_longjmp(rdram, ctx, " + name + ", " + std::to_string(jump->second) + "u)) return;";
                        const auto restart = restarts.find(name);
                        if (restart != restarts.end() && jump == longjmps.end())
                            lineC += " if (n64_longjmp(rdram, ctx, " + name + ", " + std::to_string(restart->second) + "u)) return;";
                        if (staticCoro.definedSwitches.count(name) != 0)
                        {
                            const StaticSwitch& sw = staticCoro.switches[name];
                            char text[320];
                            std::snprintf(text, sizeof(text), " { n64_task_switch(rdram, ctx, 0x%.8Xu, 0x%.8Xu, %s, %uu); return; }", sw.entry, sw.longjmpAddr, sw.longjmpName.c_str(), sw.raOffset);
                            lineC += text;
                        }
                        if (spawns.count(name) != 0 && !longjmps.empty())
                            lineC += " { n64_spawn_stack(rdram, ctx, " + longjmps.begin()->first + "); return; }";
                        const auto swapFn = swaps.find(name);
                        if (swapFn != swaps.end())
                        {
                            std::string longjmpName;
                            for (const auto& lj : longjmps) if (lj.second == swapFn->second) { longjmpName = lj.first; break; }
                            const bool selfSwap = longjmpName.empty();
                            lineC += " if (n64_swap_context(rdram, ctx, 0x" + hexAddr + "u, " + (selfSwap ? name : longjmpName) + ", " + std::to_string(swapFn->second) + "u, " + (selfSwap ? "1u" : "0u") + ")) return;";
                        }
                        inSwitch = stack.switches.count(name) != 0;
                        inRaSwap = stack.raSwaps.count(name) != 0;
                        raJump = false;
                        inSaver = inSwitch || inRaSwap || stack.savers.count(name) != 0;
                        switchJump = false;
                        switchHook.clear();
                        if (inSaver) lineC += " n64_switch_enter(ctx);";
                        coroIn = coroStarts.count(name) != 0 ? name : std::string();
                        if (!coroIn.empty()) lineC += " const recomp_context n64_entry_ = *ctx;";
                    }
                    // En el primer include del archivo: los trozos funcs_large*.c solo incluyen recomp.h
                    if (needsCoro && lineC.rfind("#include \"", 0) == 0) { lineC += "\n#include \"n64_coro.h\""; needsCoro = false; }
                    if (!stack.switches.empty() || !stack.raSwaps.empty())
                    {
                        const size_t text = lineC.find_first_not_of(" \t");
                        const bool comment = text != std::string::npos && lineC.compare(text, 2, "//") == 0;
                        if (inSaver && comment)
                        {
                            if (std::regex_search(lineC, stackStore)) switchHook = " n64_switch_save(ctx);";
                            else if (std::regex_search(lineC, stackLoad)) switchHook = " n64_switch_load(ctx);";
                            else if (inSwitch && std::regex_search(lineC, stackJump)) switchJump = true;
                            else if (inRaSwap && lineC.find(": jr          $ra") != std::string::npos) raJump = true;
                        }
                        else if (inSaver && text != std::string::npos)
                        {
                            afterLine.swap(switchHook);
                            if (raJump && lineC.compare(text, 7, "return;") == 0)
                            {
                                lineC.insert(text, "n64_switch_leave(rdram, ctx, (uint32_t)ctx->r31); ");
                                raJump = false;
                            }
                            const size_t call = switchJump ? lineC.find("LOOKUP_FUNC(ctx->r") : std::string::npos;
                            const size_t paren = call == std::string::npos ? std::string::npos : lineC.find(")(rdram, ctx);", call);
                            if (paren != std::string::npos)
                            {
                                lineC = lineC.substr(0, call) + "n64_switch_leave(rdram, ctx, (uint32_t)" + lineC.substr(call + 12, paren - call - 12) + ");";
                                switchJump = false;
                            }
                            // Llamar a un cambio despues de guardar el contexto no vuelve aqui: se vuelve a quien llamo
                            for (const auto& name : stack.switches)
                                if (lineC.compare(text, name.size(), name) == 0 && lineC.compare(text + name.size(), 13, "(rdram, ctx);") == 0)
                                    lineC += " return;";
                        }
                    }
                    if (!escapeInfo.escapes.empty())
                    {
                        const size_t text = lineC.find_first_not_of(" \t");
                        if (text != std::string::npos && lineC.compare(0, 6, "RECOMP") != 0)
                        {
                            const size_t paren = lineC.find("(rdram, ctx);", text);
                            if (paren != std::string::npos && lineC.compare(text, 5, "func_") == 0)
                            {
                                const std::string callee = lineC.substr(text, paren - text);
                                if (escapeInfo.marks.count(callee)) lineC.replace(text, paren + 13 - text, "N64_ESC_MARK(" + callee + ");");
                                else if (escapeInfo.escapes.count(callee)) lineC.replace(text, paren + 13 - text, "N64_ESC_JUMP(" + callee + ");");
                            }
                        }
                    }
                    if (!green.runner.empty())
                    {
                        if (lineC.rfind("RECOMP_FUNC void ", 0) == 0)
                        {
                            greenIn = lineC.substr(17, lineC.find('(') - 17);
                            if (greenIn == green.epilogue) lineC += " if (n64_green_leave(rdram, ctx)) { " + green.resume + "(rdram, ctx); return; }";
                        }
                        else if (greenIn == green.runner)
                        {
                            const size_t call = lineC.find("LOOKUP_FUNC(ctx->r");
                            const size_t paren = call == std::string::npos ? std::string::npos : lineC.find(")(rdram, ctx);", call);
                            if (paren != std::string::npos)
                            {
                                char address[16];
                                std::snprintf(address, sizeof(address), "0x%08Xu", green.resumeAddr);
                                lineC = lineC.substr(0, call) + "n64_green_run(rdram, ctx, (uint32_t)" + lineC.substr(call + 12, paren - call - 12) + ", " + address + ");";
                            }
                        }
                    }
                    if (!setjmps.empty())
                    {
                        const size_t call = lineC.find_first_not_of(" 	");
                        const size_t paren = lineC.find("(rdram, ctx);");
                        if (call != std::string::npos && paren != std::string::npos && paren > call)
                        {
                            const auto point = setjmps.find(lineC.substr(call, paren - call));
                            if (point != setjmps.end() && !coroIn.empty())
                            {
                                std::string jump = longjmps.begin()->first;
                                for (const auto& lj : longjmps) if (lj.second == point->second) { jump = lj.first; break; }
                                lineC += " N64_SETJMP_CORO(" + std::to_string(point->second) + "u, " + coroIn + ", " + jump + ");";
                            }
                            else if (point != setjmps.end()) lineC += " N64_SETJMP_POINT(" + std::to_string(point->second) + "u);";
                        }
                    }
                    // Una carga hacia $zero (solo para tocar la memoria) se genera como `0 = ...`, que no compila
                    const size_t first = lineC.find_first_not_of(" 	");
                    if (first != std::string::npos && lineC.compare(first, 4, "0 = ") == 0)
                    {
                        // La conversion abarca toda la expresion: `0 = x >> 3` no puede quedar `(void)x >> 3`
                        const size_t end = lineC.rfind(';');
                        if (end != std::string::npos && end > first + 4) { lineC.insert(end, ")"); lineC.replace(first, 4, "(void)("); }
                        else lineC.replace(first, 4, "(void)");  // la expresion sigue en otra linea
                    }
                    // La variable de una tabla de saltos declarada en el hueco de retardo de un salto sale repetida
                    // (el hueco se duplica): las siguientes declaraciones de la funcion quedan como asignaciones
                    if (lineC.rfind("RECOMP_FUNC ", 0) == 0) jumpVariables.clear();
                    if (first != std::string::npos && lineC.compare(first, 13, "gpr jr_addend") == 0 &&
                        !jumpVariables.insert(lineC.substr(first + 4, lineC.find(' ', first + 4) - first - 4)).second)
                        lineC.erase(first, 4);
                    size_t eqPos = lineC.find(") = ");
                    size_t semiPos = lineC.rfind(';');
                    if (eqPos != std::string::npos && semiPos != std::string::npos && semiPos > eqPos + 4)
                    {
                        size_t trim = 0;
                        while (trim < lineC.size() && (lineC[trim] == ' ' || lineC[trim] == '\t')) trim++;
                        const char* tags[] = { "MEM_W(", "MEM_WU(", "MEM_H(", "MEM_HU(", "MEM_B(", "MEM_BU(" };
                        const char* writers[] = { "n64_mem_write32", "n64_mem_write32", "n64_mem_write16", "n64_mem_write16", "n64_mem_write8", "n64_mem_write8" };
                        bool replaced = false;
                        for (int t = 0; t < 6; ++t)
                        {
                            size_t tlen = std::strlen(tags[t]);
                            if (lineC.compare(trim, tlen, tags[t]) == 0)
                            {
                                std::string args = lineC.substr(trim + tlen, eqPos - (trim + tlen));
                                // La coma que separa desplazamiento y registro: en overlays reubicables el
                                // desplazamiento es una macro con sus propios argumentos, RELOC_LO16(seccion, x)
                                size_t comma = std::string::npos;
                                for (size_t k = 0, depth = 0; k < args.size() && comma == std::string::npos; ++k)
                                {
                                    if (args[k] == '(') ++depth;
                                    else if (args[k] == ')' && depth) --depth;
                                    else if (args[k] == ',' && !depth) comma = k;
                                }
                                if (comma != std::string::npos)
                                {
                                    std::string offStr = args.substr(0, comma);
                                    std::string regStr = args.substr(comma + 1);
                                    std::string rhs = lineC.substr(eqPos + 4, semiPos - (eqPos + 4));
                                    lineC = lineC.substr(0, trim) + writers[t] + "(rdram, (uint64_t)((" + regStr + ") + (" + offStr + ")), (" + rhs + "));";
                                    replaced = true;
                                }
                                break;
                            }
                        }
                    }
                    // bltzal / bgezal (y las "likely") dejan $ra = PC + 8 aunque no salten; N64Recomp solo lo hace al llamar. Knife Edge
                    // toma el puntero a su subrutina de `$ra` justo despues de un `bltzal $zero` que nunca salta
                    {
                        static const std::regex linkBranch(R"(^\s*// 0x([0-9A-F]{8}): (?:bltzal|bgezal|bltzall|bgezall)\s+(\$\w+),)");
                        std::smatch linkMatch;
                        if (lineC.find("al") != std::string::npos && std::regex_search(lineC, linkMatch, linkBranch) && linkMatch[2].str() != "$ra")
                        {
                            char link[64];
                            std::snprintf(link, sizeof(link), "    ctx->r31 = (int32_t)0x%08Xu;",
                                          static_cast<uint32_t>(std::strtoul(linkMatch[1].str().c_str(), nullptr, 16)) + 8u);
                            afterLine = afterLine.empty() ? std::string(link) : afterLine + "\n" + link;
                        }
                    }
                    patchedLines.push_back(std::move(lineC));
                    if (!afterLine.empty()) { patchedLines.push_back(std::move(afterLine)); afterLine.clear(); }
                }
                inC.close();
                std::ofstream outC(targetPath, std::ios::trunc);
                for (const auto& pl : patchedLines) outC << pl << "\n";
            }
copiedCount++;
            // Detectar osCreateThread / osStartThread en funcs_*.c para lanzar hilos OSThread en paralelo
            if (isC && fname.rfind("funcs_", 0) == 0)
            {
                std::ifstream inOs(targetPath);
                std::string fullC((std::istreambuf_iterator<char>(inOs)), std::istreambuf_iterator<char>());
                inOs.close();
                bool modifiedOs = false;

                size_t pos = 0;
                while ((pos = fullC.find("RECOMP_FUNC void func_", pos)) != std::string::npos)
                {
                    size_t bodyStart = fullC.find('{', pos);
                    size_t bodyEnd = fullC.find("\n;}", bodyStart);
                    if (bodyStart == std::string::npos || bodyEnd == std::string::npos) break;
                    // Bloques comprimidos (func_XXXXXXXX_cN) sin libultra: son codigo del juego, sin ganchos
                    const size_t nameEnd = fullC.find('(', pos + 17);
                    if (isOverlayThunk(fullC.substr(bodyStart, bodyEnd - bodyStart)) &&
                        fullC.compare(bodyStart + 1, 22, "\n    n64_interp_call(r") != 0)
                    {
                        const std::string hook = "\n    n64_interp_call(rdram, ctx, 0x" + fullC.substr(pos + 22, 8) + "u); return;";
                        fullC.insert(bodyStart + 1, hook);
                        modifiedOs = true;
                        pos = bodyEnd + hook.size() + 3;
                        continue;
                    }
                    if (nameEnd < bodyStart && isGameBlockFunction(fullC.substr(pos + 17, nameEnd - pos - 17), osBlocks))
                    {
                        // Con libultra repartido en bloques comprimidos sin `mfc0 Status` (Knife Edge: osSetTimer en el bloque 1 y
                        // osDisableInt en el codigo sin comprimir) osSetTimer no se enganchaba y los temporizadores nunca disparaban.
                        // Se acepta solo la firma estricta (marco 0x20, 4 argumentos y los dos campos del OSTimer)
                        const std::string gameBody = signatureText(fullC, bodyStart, bodyEnd);
                        const auto gameHas = [&gameBody](const char* pattern) { return std::regex_search(gameBody, std::regex(pattern)); };
                        if (gameBody.size() < 30000 && gameBody.find("n64_os_set_timer") == std::string::npos &&
                            gameBody.find("addiu       $sp, $sp, -0x20") != std::string::npos &&
                            gameBody.find("sw          $a2, 0x28($sp)") != std::string::npos &&
                            gameBody.find("sw          $a3, 0x2C($sp)") != std::string::npos &&
                            gameHas(R"(lw\s+\$t\d, 0x3C\(\$sp\))") && gameHas(R"(sw\s+\$zero, 0x0\(\$t\d\))") &&
                            gameHas(R"(sw\s+\$zero, 0x4\(\$t\d\))") && gameHas(R"(sw\s+\$t\d, 0x18\(\$t\d\))") &&
                            gameHas(R"(sw\s+\$t\d, 0x1C\(\$t\d\))") && gameHas(R"(sw\s+\$t\d, 0x8\(\$t\d\))") &&
                            gameHas(R"(sw\s+\$t\d, 0xC\(\$t\d\))") && gameHas(R"(sw\s+\$t\d, 0x10\(\$t\d\))") &&
                            gameHas(R"(sw\s+\$t\d, 0x14\(\$t\d\))"))
                        {
                            const std::string hook = "\n    n64_os_set_timer(rdram, ctx); return;";
                            fullC.insert(bodyStart + 1, hook);
                            modifiedOs = true;
                            pos = bodyEnd + hook.size() + 3;
                            continue;
                        }
                        pos = bodyEnd + 3; continue;
                    }
                    std::string body = signatureText(fullC, bodyStart, bodyEnd);
                    // Las funciones de libultra son cortas. En una de miles de instrucciones las firmas por texto aparecen
                    // sueltas: la mezcla de sonido de Pokemon Stadium 2 pasaba por osSendMesg y bloqueaba su hilo de audio
                    size_t instrs = 0;
                    for (size_t at = body.find("// 0x"); at != std::string::npos && instrs <= 400; at = body.find("// 0x", at + 5)) ++instrs;
                    const bool libSized = instrs <= 400;

                    // Mando (libultra): se sustituyen por la lectura tactil de main.cpp
                    {
                        struct ContHook { const char* name; std::vector<const char*> needles; };
                        static const std::vector<ContHook> contHooks = {
                            { "n64_os_cont_init", { "addiu       $sp, $sp, -0x80", "0xA120", "sw          $a2, 0x88($sp)" } },
                            { "n64_os_cont_start_read_data", { "addiu       $sp, $sp, -0x20", "slti        $at, $t1, 0x10", "addiu       $t7, $zero, 0xFF", "addiu       $t2, $zero, 0x1\n" } },
                            { "n64_os_cont_get_read_data", { "lwl         $at, 0x0($t9)", "andi        $t3, $t2, 0xC0", "addiu       $a0, $a0, 0x6\n" } },  // sin mas registros: cambian (Wipeout 64)
                        };
                        for (const ContHook& ch : contHooks)
                        {
                            bool match = libSized && body.find(ch.name) == std::string::npos;
                            for (const char* needle : ch.needles) match = match && body.find(needle) != std::string::npos;
                            if (!match) continue;
                            std::string hook = std::string("\n    ") + ch.name + "(rdram, ctx); return;";
                            // osContInit deja en __osMaxControllers cuantos puertos sondear (`sb 4`). Sin el, las consultas
                            // del Controller Pak y del Rumble Pak salen vacias ("no controller pak")
                            std::smatch max;
                            static const std::regex maxControllers(R"(addiu\s+\$(\w+), \$zero, 0x4\n[\s\S]{0,400}?lui\s+\$at, 0x([0-9A-F]+)\n[\s\S]{0,400}?sb\s+\$\1, (-?)0x([0-9A-F]+)\(\$at\))");
                            if (std::string(ch.name) == "n64_os_cont_init" && std::regex_search(body, max, maxControllers))
                            {
                                const long low = std::stol(max[4].str(), nullptr, 16) * (max[3].length() ? -1 : 1);
                                char write[96];
                                std::snprintf(write, sizeof(write), "\n    n64_mem_write8(rdram, (uint64_t)(int64_t)(int32_t)0x%08Xu, 4);",
                                              static_cast<uint32_t>((std::stoul(max[2].str(), nullptr, 16) << 16) + low));
                                hook = write + hook;
                            }
                            fullC.insert(bodyStart + 1, hook);
                            bodyEnd += hook.size();
                            modifiedOs = true;
                        }
                    }
                    // Firma de osCreateThread: guarda a0..a3 en 0x20..0x2C($sp) y lee 0x30($sp)
                    if (libSized && body.find("sw          $a0, 0x28($sp)") != std::string::npos &&
                        body.find("sw          $a2, 0x30($sp)") != std::string::npos &&
                        body.find("(0X14)), (ctx->r14))") != std::string::npos &&
                        // SR inicial del hilo (0xFF03): descarta funciones del juego con el mismo marco de pila
                        body.find("$zero, 0xFF03") != std::string::npos &&
                        body.find("n64_on_os_create_thread") == std::string::npos)
                    {
                        std::string hook = "\n    n64_creator_gp = (uint32_t)ctx->r28; n64_on_os_create_thread(rdram, (uint32_t)ctx->r4, (uint32_t)ctx->r5, (uint32_t)ctx->r6, (uint32_t)ctx->r7, (uint32_t)n64_mem_read32(rdram, (uint64_t)(ctx->r29 + 0x10)));";
                        fullC.insert(bodyStart + 1, hook);
                        bodyEnd += hook.size();
                        modifiedOs = true;
                        createThreadHooked = true;
                    }
                    // Firma universal de osPiStartDma: stack -0x28, guarda a0..a3 en 0x28..0x34($sp) y sin break 7
                    else if (libSized && body.find("addiu       $sp, $sp, -0x28") != std::string::npos &&
                             body.find("sw          $a0, 0x28($sp)") != std::string::npos &&
                             body.find("sw          $a3, 0x34($sp)") != std::string::npos &&
                             body.find("break       7") == std::string::npos &&
                             // osPiStartDma arma el OSIoMesg: tipo 0xB/0xC (DMA lectura/escritura) y argumentos 5..7 desde la pila.
                             // Sin esto la firma coincidia con decenas de funciones del juego y las anulaba.
                             body.find("$zero, 0xB\n") != std::string::npos &&
                             body.find("$zero, 0xC\n") != std::string::npos &&
                             body.find("0x38($sp)") != std::string::npos &&
                             body.find("0x40($sp)") != std::string::npos &&
                             body.find("n64_os_pi_start_dma") == std::string::npos)
                    {
                        std::string hook = "\n    n64_os_pi_start_dma(rdram, ctx); return;";
                        fullC.insert(bodyStart + 1, hook);
                        bodyEnd += hook.size();
                        modifiedOs = true;
                    }
                    // osPiStartDma con otro marco de pila (ver isCompactPiStartDma)
                    else if (libSized && isCompactPiStartDma(body))
                    {
                        std::string hook = "\n    n64_os_pi_start_dma(rdram, ctx); return;";
                        fullC.insert(bodyStart + 1, hook);
                        bodyEnd += hook.size();
                        modifiedOs = true;
                    }
                    // Firma universal de osRecvMesg: stack -0x28, guarda a0..a2 en 0x28..0x30($sp) y tiene break 7
                    else if (libSized && body.find("addiu       $sp, $sp, -0x28") != std::string::npos &&
                             body.find("sw          $a0, 0x28($sp)") != std::string::npos &&
                             body.find("sw          $a2, 0x30($sp)") != std::string::npos &&
                             body.find("break       7") != std::string::npos &&
                             // osRecvMesg no compara validCount con msgCount (slt); osJamMesg/osSendMesg si
                             body.find("slt         $at") == std::string::npos &&
                             // y recorre la cola: validCount, first, msgCount y el vector de mensajes
                             std::regex_search(body, std::regex(R"(lw\s+\$\w+, 0x8\(\$)")) &&
                             std::regex_search(body, std::regex(R"(lw\s+\$\w+, 0xC\(\$)")) &&
                             std::regex_search(body, std::regex(R"(lw\s+\$\w+, 0x10\(\$)")) &&
                             std::regex_search(body, std::regex(R"(lw\s+\$\w+, 0x14\(\$)")) &&
                             body.find("n64_os_recv_mesg") == std::string::npos)
                    {
                        std::string hook = "\n    n64_os_recv_mesg(rdram, ctx); return;";
                        fullC.insert(bodyStart + 1, hook);
                        bodyEnd += hook.size();
                        modifiedOs = true;
                    }
                    // Firma universal de osSendMesg: stack -0x38, guarda a0..a2 en 0x38..0x40($sp) y tiene break 7
                    else if (libSized && body.find("addiu       $sp, $sp, -0x38") != std::string::npos &&
                             body.find("sw          $a0, 0x38($sp)") != std::string::npos &&
                             body.find("sw          $a2, 0x40($sp)") != std::string::npos &&
                             body.find("break       7") != std::string::npos &&
                             // El marco y la division solos no bastan (Cruis'n USA los cumple en una rutina grafica):
                             // debe leer validCount, first, msgCount y el vector de mensajes de la cola
                             std::regex_search(body, std::regex(R"(lw\s+\$\w+, 0x8\(\$(?!sp))")) &&
                             std::regex_search(body, std::regex(R"(lw\s+\$\w+, 0xC\(\$(?!sp))")) &&
                             std::regex_search(body, std::regex(R"(lw\s+\$\w+, 0x10\(\$(?!sp))")) &&
                             std::regex_search(body, std::regex(R"(lw\s+\$\w+, 0x14\(\$(?!sp))")) &&
                             body.find("n64_os_send_mesg") == std::string::npos)
                    {
                        std::string hook = "\n    n64_os_send_mesg(rdram, ctx); return;";
                        fullC.insert(bodyStart + 1, hook);
                        bodyEnd += hook.size();
                        modifiedOs = true;
                    }
                    // Las tareas del RSP no necesitan gancho: llegan por los registros SP_* (MMIO)
                    // send_display_list: spTask->state = 0 y envia MESG_START_GFX_SPTASK (0x67)
                    if (body.find("(0X48)), (0)") != std::string::npos &&
                        body.find("addiu       $a1, $zero, 0x67") != std::string::npos &&
                        body.find("n64_os_sp_task_start_go") == std::string::npos &&
                        body.find("n64_on_send_display_list") == std::string::npos)
                    {
                        std::string hook = "\n    n64_on_send_display_list(rdram, ctx);";
                        fullC.insert(bodyStart + 1, hook);
                        bodyEnd += hook.size();
                        modifiedOs = true;
                    }
                    // Firma de osStartThread: lee state en 0x10($a0) con MEM_H/MEM_HU
                    else if ((body.find("MEM_H(ctx->r4, 0X10)") != std::string::npos || body.find("MEM_HU(ctx->r4, 0X10)") != std::string::npos) &&
                             body.size() < 2600 &&
                             body.find("n64_on_os_start_thread") == std::string::npos)
                    {
                        std::string hook = "\n    n64_on_os_start_thread(rdram, (uint32_t)ctx->r4);";
                        fullC.insert(bodyStart + 1, hook);
                        bodyEnd += hook.size();
                        modifiedOs = true;
                    }
                    // osSetTimer: borra los enlaces del OSTimer y copia sus argumentos (los dos ultimos de la pila).
                    // No hay interrupcion de comparacion: el runtime lleva los temporizadores
                    // Con otro marco de pila (libultra sin optimizar: Pokemon Stadium 2, marco 0x38) los argumentos de pila estan
                    // en marco+0x10..+0x1C: se calcula donde caen $a2/$a3 y el ultimo argumento
                    bool timerFrame = body.find("addiu       $sp, $sp, -0x20") != std::string::npos &&
                        body.find("sw          $a2, 0x28($sp)") != std::string::npos &&
                        body.find("sw          $a3, 0x2C($sp)") != std::string::npos &&
                        std::regex_search(body, std::regex(R"(lw\s+\$t\d, 0x3C\(\$sp\))"));
                    if (!timerFrame && body.size() < 30000) {
                        std::smatch frameMatch;
                        if (std::regex_search(body, frameMatch, std::regex(R"(addiu\s+\$sp, \$sp, -0x([0-9A-F]+)\n)"))) {
                            const unsigned frameSize = static_cast<unsigned>(std::strtoul(frameMatch[1].str().c_str(), nullptr, 16));
                            char a2Store[48], a3Store[48], lastLoad[48];
                            std::snprintf(a2Store, sizeof(a2Store), R"(sw\s+\$a2, 0x%X\(\$sp\))", frameSize + 8u);
                            std::snprintf(a3Store, sizeof(a3Store), R"(sw\s+\$a3, 0x%X\(\$sp\))", frameSize + 12u);
                            std::snprintf(lastLoad, sizeof(lastLoad), R"(lw\s+\$t\d, 0x%X\(\$sp\))", frameSize + 28u);
                            timerFrame = frameSize != 0x20u && frameSize >= 0x20u && frameSize <= 0x60u && std::regex_search(body, std::regex(a2Store)) &&
                                         std::regex_search(body, std::regex(a3Store)) && std::regex_search(body, std::regex(lastLoad));
                        }
                    }
                    if (timerFrame &&
                        std::regex_search(body, std::regex(R"(sw\s+\$zero, 0x0\(\$t\d\))")) &&
                        std::regex_search(body, std::regex(R"(sw\s+\$zero, 0x4\(\$t\d\))")) &&
                        std::regex_search(body, std::regex(R"(sw\s+\$t\d, 0x18\(\$t\d\))")) &&
                        std::regex_search(body, std::regex(R"(sw\s+\$t\d, 0x1C\(\$t\d\))")) &&
                        body.find("n64_os_set_timer") == std::string::npos)
                    {
                        const std::string hook = "\n    n64_os_set_timer(rdram, ctx); return;";
                        fullC.insert(bodyStart + 1, hook);
                        bodyEnd += hook.size();
                        modifiedOs = true;
                    }
                    // Hilos de libultra (planificador por prioridad del runtime). Se reconocen por lo que hacen con
                    // OSThread: prioridad en 0x4 y estado (halfword) en 0x10. __osEnqueueAndYield no se recompila
                    {
                        const auto has = [&body](const char* pattern) { return std::regex_search(body, std::regex(pattern)); };
                        size_t lines = 0;  // instrucciones (aprox.: las de los huecos de retardo salen repetidas)
                        for (size_t at = body.find("// 0x"); at != std::string::npos; at = body.find("// 0x", at + 5)) ++lines;
                        const bool frame = lines < 130 && has(R"(addiu\s+\$sp, \$sp, -0x28)");
                        const char* threadHook = nullptr;
                        // osStartThread: segun el estado (STOPPED 1 / WAITING 8) pasa el hilo a RUNNABLE 2
                        if (frame && lines > 20 && has(R"(sw\s+\$a0, 0x28\(\$sp\))") && !has(R"(\$a2, 0x30\(\$sp\))") &&
                            has(R"(lhu\s+\$\w+, 0x10\(\$)") && has(R"(addiu\s+\$at, \$zero, 0x1\n)") &&
                            has(R"(addiu\s+\$at, \$zero, 0x8\n)") && has(R"(addiu\s+\$t\d, \$zero, 0x2\n)") &&
                            has(R"(sh\s+\$t\d, 0x10\(\$)") && has(R"(slt\s+\$at, \$t\d, \$t\d)") && has(R"(lw\s+\$t\d, 0x4\(\$)"))
                            threadHook = "n64_os_start_thread";
                        // osSetThreadPri(hilo, prioridad)
                        else if (frame && lines > 20 && has(R"(sw\s+\$a0, 0x28\(\$sp\))") && has(R"(sw\s+\$a1, 0x2C\(\$sp\))") &&
                                 !has(R"(\$a2, 0x30\(\$sp\))") && has(R"(sw\s+\$t\d, 0x4\(\$t\d\))") &&
                                 has(R"(lhu\s+\$t\d, 0x10\(\$)") && has(R"(addiu\s+\$at, \$zero, 0x1\n)") &&
                                 has(R"(slt\s+\$at, \$t\d, \$t\d)"))
                            threadHook = "n64_os_set_thread_pri";
                        // osYieldThread: sin argumentos, marca el hilo actual RUNNABLE y cede
                        else if (lines > 8 && lines <= 26 && has(R"(addiu\s+\$t\d, \$zero, 0x2\n)") &&
                                 has(R"(sh\s+\$t\d, 0x10\(\$t\d\))") && has(R"(lw\s+\$t\d, 0x[0-9A-F]+\(\$t\d\))") &&
                                 !has(R"(\$a0, 0x\w+\(\$sp\))") && has(R"(jal[\s\S]*jal[\s\S]*jal)"))
                            threadHook = "n64_os_yield_thread";
                        // osStopThread / osDestroyThread (IDO): sacan el hilo de las colas de libultra, que aqui no se
                        // mantienen; la funcion original recorreria una lista sin fin (Banjo-Tooie)
                        else if (lines >= 25 && lines <= 100 && has(R"(sw\s+\$a0, 0x(28|38)\(\$sp\))") &&
                                 !has(R"(sw\s+\$a1, 0x(2C|3C)\(\$sp\))") && has(R"(lhu\s+\$\w+, 0x10\(\$)") &&
                                 !has(R"(slt\s+\$)") && !has("break ") && has(R"(jal[\s\S]*jal[\s\S]*jal)"))
                        {
                            if (has(R"(sh\s+\$\w+, 0x10\(\$)") && has(R"(addiu\s+\$at, \$zero, 0x2\n)") &&
                                has(R"(addiu\s+\$at, \$zero, 0x4\n)") && has(R"(addiu\s+\$at, \$zero, 0x8\n)"))
                                threadHook = "n64_os_stop_thread";
                            else if (!has(R"(sh\s+\$\w+, 0x10\(\$)") &&
                                     has(R"(addiu\s+\$at, \$zero, 0x1\n)") && has(R"(lw\s+\$\w+, 0xC\(\$)") && has(R"(sw\s+\$\w+, 0xC\(\$)"))
                                threadHook = "n64_os_destroy_thread";
                        }
                        if (threadHook && body.find(threadHook) == std::string::npos)
                        {
                            const std::string hook = std::string("\n    ") + threadHook + "(rdram, ctx); return;";
                            fullC.insert(bodyStart + 1, hook);
                            bodyEnd += hook.size();
                            modifiedOs = true;
                            if (std::string(threadHook) == "n64_os_start_thread") hasThreadScheduler = true;
                            logs.push_back(std::string("Gancho de hilos: ") + threadHook);
                        }
                        // osGetThreadPri / osGetThreadId: con NULL leen __osRunningThread, que nuestro planificador no
                        // mantiene. El runtime rellena el hilo actual y la funcion original sigue
                        if (lines <= 10 && has(R"(bne\s+\$a0, \$zero)") && has(R"(lui\s+\$a0, 0x8)") &&
                            has(R"(lw\s+\$a0, -?0x[0-9A-F]+\(\$a0\))") && has(R"(lw\s+\$v0, 0x(4|14)\(\$a0\))") &&
                            body.find("n64_on_os_get_thread") == std::string::npos)
                        {
                            const std::string hook = "\n    n64_on_os_get_thread(rdram, ctx);";
                            fullC.insert(bodyStart + 1, hook);
                            bodyEnd += hook.size();
                            modifiedOs = true;
                            logs.push_back("Gancho de hilos: n64_on_os_get_thread");
                        }
                    }
                    // osSetIntMask: lee y escribe Status y la mascara del MI (0xA430000C), devuelve la anterior en $v0 (0xFF01)
                    if (body.size() < 9000 && body.find("cop0_status_write") != std::string::npos && body.find("jal ") == std::string::npos &&
                        body.find("n64_on_os_") == std::string::npos && body.find("n64_os_") == std::string::npos &&
                        body.find("0xA430") != std::string::npos && std::regex_search(body, std::regex(R"(andi\s+\$v0, \$\w+, 0xFF01\b)")))
                    {
                        const std::string hook = "\n    n64_on_os_set_int_mask(rdram, ctx);";
                        fullC.insert(bodyStart + 1, hook);
                        bodyEnd += hook.size();
                        body.insert(1, hook);
                        modifiedOs = true;
                        logs.push_back("Gancho de interrupciones: n64_on_os_set_int_mask");
                    }
                    // __osDisableInt / __osRestoreInt: hojas cortas que quitan o devuelven el bit IE del registro Status
                    if (body.size() < 3000 && body.find("cop0_status_write") != std::string::npos && body.find("jal ") == std::string::npos &&
                        body.find("n64_on_os_") == std::string::npos && body.find("n64_os_") == std::string::npos)
                    {
                        const char* name = nullptr;
                        if (std::regex_search(body, std::regex(R"(andi\s+\$v0, \$\w+, 0x1\b)"))) name = "n64_on_os_disable_int";
                        else if (std::regex_search(body, std::regex(R"(\sor\s+\$\w+, \$\w+, \$a0\b)"))) name = "n64_on_os_restore_int";
                        if (name)
                        {
                            const std::string hook = std::string("\n    ") + name + "(rdram, ctx);";
                            fullC.insert(bodyStart + 1, hook);
                            bodyEnd += hook.size();
                            body.insert(1, hook);
                            modifiedOs = true;
                            logs.push_back(std::string("Gancho de interrupciones: ") + name);
                        }
                    }
                    // Las mismas funciones en la libultra de GCC, si la de IDO no ha reconocido esta
                    if (body.find("n64_os_") == std::string::npos && body.find("n64_on_os_") == std::string::npos &&
                        !libultraEventHook(body) && fullC.compare(bodyStart + 1, 9, "\n    n64_") != 0)
                    {
                        bool replaces = false;
                        if (const char* hookName = libultraGccHook(body, replaces))
                        {
                            const std::string hook = std::string("\n    ") + (std::string(hookName) == "n64_on_os_create_thread" ? "n64_creator_gp = (uint32_t)ctx->r28; " : "") + hookName +
                                (std::string(hookName) == "n64_on_os_create_thread"
                                     ? "(rdram, (uint32_t)ctx->r4, (uint32_t)ctx->r5, (uint32_t)ctx->r6, (uint32_t)ctx->r7, (uint32_t)n64_mem_read32(rdram, (uint64_t)(ctx->r29 + 0x10)));"
                                     : replaces ? "(rdram, ctx); return;" : "(rdram, ctx);");
                            fullC.insert(bodyStart + 1, hook);
                            bodyEnd += hook.size();
                            modifiedOs = true;
                            if (std::string(hookName) == "n64_os_start_thread") hasThreadScheduler = true;
                            if (std::string(hookName) == "n64_on_os_create_thread") createThreadHooked = true;
                            logs.push_back(std::string("Gancho de libultra (GCC): ") + hookName);
                        }
                    }
                    // osSetEventMesg / osViSetEvent: el runtime necesita saber a que cola avisar en cada
                    // interrupcion. La funcion original sigue ejecutandose.
                    if (const char* hookName = libultraEventHook(body))
                    {
                        const std::string hook = std::string("\n    ") + hookName + "(rdram, ctx);";
                        fullC.insert(bodyStart + 1, hook);
                        bodyEnd += hook.size();
                        modifiedOs = true;
                    }
                    pos = bodyEnd + 3;
                }
                if (separateJumpTableDeclarations(fullC)) modifiedOs = true;
                if (const int returns = fixReturnThroughRegister(fullC))
                {
                    modifiedOs = true;
                    logs.push_back("Retornos por registro en " + fname + ": " + std::to_string(returns));
                }
                if (const int odd = fullFpu ? 0 : fixOddFloatRegisters(fullC))
                {
                    modifiedOs = true;
                    logs.push_back("Registros FPU impares corregidos en " + fname + ": " + std::to_string(odd));
                }
                if (const int spins = addSpinYields(fullC))
                {
                    modifiedOs = true;
                    logs.push_back("Bucles de espera con relevo en " + fname + ": " + std::to_string(spins));
                }
                if (modifiedOs)
                {
                    std::ofstream outOs(targetPath, std::ios::trunc);
                    outOs << fullC;
                }
            }
}
}
    {
        const std::vector<UsoSection> uso = readUsoSections(std::filesystem::path(recompOutputDir) / "symbols.toml");
        if (!uso.empty())
        {
            std::ifstream in(std::filesystem::path(recompOutputDir) / "recomp_rom.z64", std::ios::binary);
            const std::vector<uint8_t> image((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
            if (!patchUsoModules(recompDir, uso, image, createThreadHooked, hasThreadScheduler, logs))
            {
                logs.push_back("ERROR: No se pudieron adaptar los modulos USO");
                return false;
            }
        }
    }
}
if (!next("Generando las funciones de apoyo", 0.7f, 0.86f)) return false;
{
    logs.push_back("Archivos recompilados copiados a recomp/: " + std::to_string(copiedCount));
    // Generar stubs automaticos para funciones declaradas en funcs.h pero omitidas en funcs_*.c
    int copiedCount = 0;
        std::filesystem::path recompDir = std::filesystem::path(androidOutDir) / "app" / "src" / "main" / "cpp" / "recomp";
    {
        std::unordered_set<std::string> definedFuncs;
        for (const auto& entry : std::filesystem::directory_iterator(recompDir, ec))
        {
            if (!entry.is_regular_file(ec) || entry.path().extension() != ".c") continue;
            std::ifstream cf(entry.path());
            std::string cline;
            while (std::getline(cf, cline))
            {
                size_t p = cline.find("void ");
                size_t b = cline.find("(uint8_t* rdram, recomp_context* ctx)");
                if (p != std::string::npos && b != std::string::npos && b > p + 5 && cline.find('{', b) != std::string::npos)
                {
                    std::string fname = cline.substr(p + 5, b - (p + 5));
                    while (!fname.empty() && fname.back() == ' ') fname.pop_back();
                    definedFuncs.insert(fname);
                }
            }
        }

        const std::vector<RomSection> romSections = readRomSections(std::filesystem::path(recompOutputDir) / "symbols.toml");
        // Con bloques comprimidos las secciones apuntan a la imagen ampliada
        std::filesystem::path romImage = std::filesystem::path(recompOutputDir) / "recomp_rom.z64";
        if (!std::filesystem::exists(romImage, ec)) romImage = std::filesystem::path(recompOutputDir) / "normalized.z64";
        std::ifstream romIn(romImage, std::ios::binary);
        const std::vector<uint8_t> romBytes((std::istreambuf_iterator<char>(romIn)), std::istreambuf_iterator<char>());
        const std::map<std::string, FunctionSignature> stubSignatures = readSignatures(
            std::filesystem::path(recompOutputDir) / "symbols.toml", romBytes);
        ExportCoverage cover;
        cover.translated = definedFuncs.size();
        // Cuerpo de un stub: vacio (devuelve 0), salvo las funciones de hardware reconocidas y las entradas de tablas
        // de overlays como las de Banjo-Tooie (`syscall`, o el `j` ya escrito encima), que atiende el interprete
        const std::vector<UsoSection> usoSections = readUsoSections(std::filesystem::path(recompOutputDir) / "symbols.toml");
        auto stubBody = [&](const std::string& fname) -> std::string {
            const uint32_t address = usoSections.empty() ? 0u : functionAddress(fname);
            if (const UsoSection* module = address ? usoSectionAt(usoSections, address) : nullptr)
            {
                if (const char* hook = hardwareHookFor(fname, romSections, romBytes, osBlocks))
                {
                    logs.push_back("Hardware HLE: " + fname + " -> " + hook);
                    ++cover.runtime;
                    return std::string("{ ") + hook + "(rdram, ctx); }";
                }
                char call[128];
                std::snprintf(call, sizeof(call), "{ n64_interp_call(rdram, ctx, (uint32_t)section_addresses[%u] + 0x%Xu); }",
                              module->index, address - module->vram);
                ++cover.interpreted;
                return call;
            }
            const auto signature = stubSignatures.find(fname);
            if (signature != stubSignatures.end() && fname.size() >= 13 && fname.rfind("func_", 0) == 0 &&
                ((signature->second.first & 0xFC00003Fu) == 0x0000000Cu ||
                 ((signature->second.first >> 26) == 2u && ((signature->second.second >> 16) == 0x2008u ||
                                                            (signature->second.second >> 16) == 0x3808u))))
            {
                char call[64];
                std::snprintf(call, sizeof(call), "{ n64_interp_call(rdram, ctx, 0x%.8su); }", fname.c_str() + 5);
                ++cover.interpreted;
                return call;
            }
            if (const char* hook = hardwareHookFor(fname, romSections, romBytes, osBlocks))
            {
                logs.push_back("Hardware HLE: " + fname + " -> " + hook);
                ++cover.runtime;
                return std::string("{ ") + hook + "(rdram, ctx); }";
            }
            if (fname.rfind("func_", 0) == 0 && writesTlbEntry(fname, romSections, romBytes))
            {
                char call[64];
                std::snprintf(call, sizeof(call), "{ n64_interp_call(rdram, ctx, 0x%.8su); }", fname.c_str() + 5);
                logs.push_back("Mapa de TLB propio del juego: " + fname);
                ++cover.interpreted;
                return call;
            }
            // Codigo que el recompilador no supo traducir: se interpreta, salvo las rutinas de hardware (coprocesador
            // del sistema o cache), que en este runtime no tienen nada que hacer
            if (signature != stubSignatures.end() && !signature->second.hardware && signature->second.first != 0 &&
                fname.size() >= 13 && fname.rfind("func_", 0) == 0)
            {
                char call[64];
                std::snprintf(call, sizeof(call), "{ n64_interp_call(rdram, ctx, 0x%.8su); }", fname.c_str() + 5);
                ++cover.interpreted;
                return call;
            }
            // Funciones que solo existen como destino de un `jal` (sin entrada en el mapa de simbolos): si son codigo
            // corriente, al interprete
            bool hardware = signature != stubSignatures.end() && signature->second.hardware;
            const bool isStatic = fname.rfind("static_", 0) == 0 && fname.size() >= 17;
            // `func_XXXXXXXX_cN` es la copia de una funcion en el bloque comprimido N: tambien es codigo corriente
            bool blockCopy = fname.rfind("func_", 0) == 0 && fname.size() >= 15 && fname.size() <= 17 && fname[13] == '_' && fname[14] == 'c';
            for (size_t k = 15; blockCopy && k < fname.size(); ++k) blockCopy = std::isdigit(static_cast<unsigned char>(fname[k])) != 0;
            if (blockCopy && signature == stubSignatures.end())
            {
                // Su codigo esta en la RDRAM cuando se llama (el bloque ya se descomprimio): al interprete
                char call[64];
                std::snprintf(call, sizeof(call), "{ n64_interp_call(rdram, ctx, 0x%.8su); }", fname.c_str() + 5);
                ++cover.interpreted;
                return call;
            }
            if (isStatic || (signature == stubSignatures.end() && fname.rfind("func_", 0) == 0 && (fname.size() == 13)))
            {
                const uint32_t vram = static_cast<uint32_t>(std::strtoul(fname.c_str() + (isStatic ? fname.size() - 8 : 5), nullptr, 16));
                // La seccion de un `static_N_` es la N; la de las demas, la que contiene la direccion
                size_t index = isStatic ? std::strtoul(fname.c_str() + 7, nullptr, 10) : 0;
                while (!isStatic && index < romSections.size() && !(vram >= romSections[index].vram && vram - romSections[index].vram < romSections[index].size)) ++index;
                // La seccion 0 se declara casi tan grande como la RDRAM, pero el arranque solo copia 1 MiB: mas alla,
                // la ROM en linea no es lo que habra en esa direccion
                const bool farFromBoot = isStatic && index == 0 && !romSections.empty() && vram >= romSections[0].vram + 0x100000u;
                if (!farFromBoot && index < romSections.size() && vram >= romSections[index].vram && vram - romSections[index].vram < romSections[index].size)
                {
                    const int kind = classifyStatic(romBytes, static_cast<size_t>(romSections[index].rom) + (vram - romSections[index].vram));
                    // 0: en el cartucho no hay ahi una rutina reconocible porque el juego la descomprime o la carga despues
                    // (Rush 2 la llamaba desde su hilo principal y, vacia, el hilo terminaba): al interprete igualmente
                    if (kind != 2)
                    {
                        // osStartThread dentro de codigo que el recompilador no tradujo: el runtime la sustituye por firma, asi que
                        // el planificador de hilos por prioridad se activa igual que si la hubiera enganchado aqui (NHL Breakaway)
                        if (!hasThreadScheduler && createThreadHooked)
                        {
                            const size_t base = static_cast<size_t>(romSections[index].rom) + (vram - romSections[index].vram);
                            const n64sig::Match sig = n64sig::classify([&](uint32_t pc, uint32_t& word) {
                                const size_t at = base + (pc - vram);
                                if (at + 4 > romBytes.size()) return false;
                                word = (static_cast<uint32_t>(romBytes[at]) << 24) | (static_cast<uint32_t>(romBytes[at + 1]) << 16) |
                                       (static_cast<uint32_t>(romBytes[at + 2]) << 8) | static_cast<uint32_t>(romBytes[at + 3]);
                                return true;
                            }, vram);
                            if (sig.name && sig.replaces && std::string(sig.name) == "n64_os_start_thread")
                            {
                                hasThreadScheduler = true;
                                logs.push_back("osStartThread sin traducir reconocida por firma en " + fname + ": planificador de hilos activo");
                            }
                        }
                        char call[64];
                        std::snprintf(call, sizeof(call), "{ n64_interp_call(rdram, ctx, 0x%.8Xu); }", vram);
                        ++cover.interpreted;
                        return call;
                    }
                    // Parece de hardware, pero el juego puede haber descomprimido codigo encima (Extreme-G): se decide al llamarla
                    const size_t at = static_cast<size_t>(romSections[index].rom) + (vram - romSections[index].vram);
                    if (at + 4 <= romBytes.size())
                    {
                        const uint32_t romWord = (static_cast<uint32_t>(romBytes[at]) << 24) | (static_cast<uint32_t>(romBytes[at + 1]) << 16) |
                                                 (static_cast<uint32_t>(romBytes[at + 2]) << 8) | static_cast<uint32_t>(romBytes[at + 3]);
                        char call[96];
                        std::snprintf(call, sizeof(call), "{ n64_interp_call_if_changed(rdram, ctx, 0x%.8Xu, 0x%.8Xu); }", vram, romWord);
                        ++cover.hardware;
                        return call;
                    }
                    hardware = kind == 2;
                }
                else if (isStatic && vram >= 0x80000400u && vram < 0x80800000u)
                {
                    // Codigo que el juego carga por su cuenta (Top Gear Hyper-Bike copia a 0x803F0000 la rutina que prepara
                    // los mandos). Al llamarlo ya esta en memoria: al interprete
                    char call[64];
                    std::snprintf(call, sizeof(call), "{ n64_interp_call(rdram, ctx, 0x%.8Xu); }", vram);
                    ++cover.interpreted;
                    return call;
                }
                else if (isStatic && vram >= 0x80800000u && vram < 0xA0000000u)
                {
                    // Mas alla de la RAM: el juego corre desde una ventana de la TLB (Factor 5: 0x40000000) y sus `jal` saltan a codigo
                    // que pagina de la ROM (0x410D5428); con los 4 bits altos de KSEG0 parece fuera de la memoria. El interprete
                    // lo busca en la ventana y, si no la hay, no hace nada (como la rutina vacia de antes)
                    char call[64];
                    std::snprintf(call, sizeof(call), "{ n64_interp_call(rdram, ctx, 0x%.8Xu); }", vram);
                    ++cover.interpreted;
                    return call;
                }
            }
            if (hardware) ++cover.hardware;
            else ++cover.empty;
            return "{ (void)rdram; ctx->r2 = 0; }";
        };

        // Sustitutos que solo mandan al interprete: no van a la tabla de funciones. Si estan, el interprete los toma por codigo
        // recompilado y anida una ejecucion en cada llamada; el cambio de tarea de EA (WCW Mayhem) volvia asi a quien lo pedia
        std::set<std::string> interpretedStubs;
        std::ofstream stubsOut(recompDir / "missing_stubs.c", std::ios::trunc);
        if (stubsOut.is_open())
        {
            stubsOut << "#include \"recomp.h\"\n#include \"funcs.h\"\n";
            const StaticCoro staticCoro = findStaticTaskSwitch(recompOutputDir, romSections, romBytes, !guestSetjmpFound);
            if (!staticCoro.switches.empty())
            {
                stubsOut << "#include \"n64_coro.h\"\n";
                for (const auto& found : staticCoro.switches)
                {
                    logs.push_back("Cambio de proceso del juego: " + found.first + " (longjmp " + found.second.longjmpName + ")");
                    if (staticCoro.viaDefined && !staticCoro.definedSwitches.count(found.first)) taskSwitchEntries.emplace_back(found.second.entry, found.first);
                }
            }
            stubsOut << "\n";
            // Los cambios de proceso y sus longjmp van por las corrutinas del runtime
            auto stubText = [&](const std::string& name) {
                const auto sw = staticCoro.switches.find(name);
                if (sw != staticCoro.switches.end())
                {
                    char text[320];
                    std::snprintf(text, sizeof(text), "{ n64_task_switch(rdram, ctx, 0x%.8Xu, 0x%.8Xu, %s, %uu); }", sw->second.entry, sw->second.longjmpAddr, sw->second.longjmpName.c_str(), sw->second.raOffset);
                    return std::string(text);
                }
                std::string body = stubBody(name);
                const auto jump = staticCoro.longjmps.find(name);
                if (!staticCoro.switches.empty() && jump != staticCoro.longjmps.end() && body.rfind("{ n64_interp_call", 0) == 0)
                    body = "{ if (n64_longjmp(rdram, ctx, " + name + ", " + std::to_string(jump->second) + "u)) return; n64_longjmp_tail" + body.substr(body.find('('));
                return body;
            };
            int stubCount = 0;

            std::ifstream hf(recompDir / "funcs.h");
            std::string hline;
            while (std::getline(hf, hline))
            {
                size_t p = hline.find("void ");
                size_t b = hline.find("(uint8_t* rdram, recomp_context* ctx);");
                if (p != std::string::npos && b != std::string::npos && b > p + 5)
                {
                    std::string fname = hline.substr(p + 5, b - (p + 5));
                    while (!fname.empty() && fname.back() == ' ') fname.pop_back();
                    if (!fname.empty() && definedFuncs.find(fname) == definedFuncs.end())
                    {
                        definedFuncs.insert(fname);
                        if (fname.rfind("static_0_", 0) == 0 && fname.size() == 17) {
                            std::string low = "func_";
                            for (size_t k = 9; k < 17; ++k) low.push_back((char)std::tolower((unsigned char)fname[k]));
                            if (definedFuncs.find(low) != definedFuncs.end()) {
                                stubsOut << "void " << fname << "(uint8_t* rdram, recomp_context* ctx) { " << low << "(rdram, ctx); }\n";
                                stubCount++;
                                ++cover.runtime;
                                continue;
                            }
                        }
                        const std::string text = stubText(fname);
                        if (text.rfind("{ n64_interp_call(", 0) == 0) interpretedStubs.insert(fname);
                        stubsOut << "void " << fname << "(uint8_t* rdram, recomp_context* ctx) " << text << "\n";
                        stubCount++;
                    }
                }
            }

            // Tambien generar stubs para llamadas static_0_XXXXXXXX(rdram, ctx);
            for (const auto& entry : std::filesystem::directory_iterator(recompDir, ec))
            {
                if (!entry.is_regular_file(ec) || entry.path().extension() != ".c") continue;
                if (entry.path().filename() == "missing_stubs.c") continue;
                std::ifstream cf(entry.path());
                std::string cline;
                while (std::getline(cf, cline))
                {
                    size_t callPos = cline.find("(rdram, ctx);");
                    if (callPos == std::string::npos || callPos == 0) continue;
                    size_t start = callPos;
                    while (start > 0 && (std::isalnum(static_cast<unsigned char>(cline[start - 1])) || cline[start - 1] == '_'))
                        start--;
                    std::string fname = cline.substr(start, callPos - start); if (fname.rfind("n64_", 0) == 0 || fname.rfind("rcp_", 0) == 0) continue; if (fname.rfind("n64_", 0) == 0 || fname.rfind("rcp_", 0) == 0) continue;
                    if (!fname.empty() && definedFuncs.find(fname) == definedFuncs.end())
                    {
                        definedFuncs.insert(fname);
                        if (fname.rfind("static_0_", 0) == 0 && fname.size() == 17) {
                            std::string low = "func_";
                            for (size_t k = 9; k < 17; ++k) low.push_back((char)std::tolower((unsigned char)fname[k]));
                            if (definedFuncs.find(low) != definedFuncs.end()) {
                                stubsOut << "void " << fname << "(uint8_t* rdram, recomp_context* ctx) { " << low << "(rdram, ctx); }\n";
                                stubCount++;
                                ++cover.runtime;
                                continue;
                            }
                        }
                        const std::string text = stubText(fname);
                        if (text.rfind("{ n64_interp_call(", 0) == 0) interpretedStubs.insert(fname);
                        stubsOut << "void " << fname << "(uint8_t* rdram, recomp_context* ctx) " << text << "\n";
                        stubCount++;
                    }
                }
            }

            logs.push_back("Stubs generados para funciones omitidas: " + std::to_string(stubCount));
            {
                const size_t total = cover.total();
                char line[320];
                std::snprintf(line, sizeof(line), "Cobertura de funciones: %zu de %zu (%.2f %%): %zu en C, %zu en el runtime, %zu interpretadas, "
                              "%zu de hardware sin efecto en Android; %zu sin cubrir", total - cover.empty, total,
                              total ? 100.0 * static_cast<double>(total - cover.empty) / static_cast<double>(total) : 0.0,
                              cover.translated, cover.runtime, cover.interpreted, cover.hardware, cover.empty);
                logs.push_back(line);
                if (coverage) *coverage = cover;
            }
    // Generar tabla de despacho de funciones por VRAM (func_table.c)
    if (!next("Generando la tabla de funciones", 0.86f, 0.94f)) return false;
    {
        std::vector<std::pair<uint32_t, std::string>> entries;
        for (const auto& fn : definedFuncs)
        {
            if (fn.rfind("func_", 0) == 0 && fn.size() >= 13 && fn.find("_r", 5) == std::string::npos)
            {
                std::string hexPart = fn.substr(5, 8);
                char* endp = nullptr;
                uint32_t addr = static_cast<uint32_t>(std::strtoul(hexPart.c_str(), &endp, 16));
                // Por debajo de 8 MiB: programas enlazados en direcciones virtuales bajas (NFL Quarterback Club)
                if (endp && *endp == '\0' && (addr >= 0x70000000u || (addr >= 0x400u && addr < 0x00800000u)) && !interpretedStubs.count(fn))
                {
                    entries.emplace_back(addr, fn);
                }
            }
        }
        // Un hilo interpretado que llama al cambio de proceso debe pasar por n64_task_switch y no ejecutar su codigo suelto
        for (const auto& found : taskSwitchEntries)
            if (found.first >= 0x70000000u) entries.push_back(found);
        std::sort(entries.begin(), entries.end());
        const bool lowCode = !entries.empty() && entries.front().first < 0x00800000u;
        const bool bootWindowCode = std::any_of(entries.begin(), entries.end(),
                                                [](const auto& e) { return e.first >= 0x70000000u && e.first < 0x80000000u; });
        const std::map<std::string, FunctionSignature> signatures = readSignatures(
            std::filesystem::path(recompOutputDir) / "symbols.toml", romBytes);

        // Codigo enlazado en 0x00200000 + RAM (Acclaim): el analizador presenta la seccion principal 2 MiB por encima de donde
        // IPL3 la deja. Las funciones se llaman por esa direccion; su contenido esta en la RAM, `vramShift` mas abajo
        uint32_t vramShift = 0;
        if (!romSections.empty() && romSections.front().vram > header.loadAddress &&
            romSections.front().vram - header.loadAddress >= 0x100000u && romSections.front().vram - header.loadAddress < 0x00800000u &&
            (romSections.front().vram - header.loadAddress) % 0x10000u == 0)
            vramShift = romSections.front().vram - header.loadAddress;
        char shiftText[32];
        std::snprintf(shiftText, sizeof(shiftText), "0x%Xu", vramShift);
        const std::string physical = vramShift ? std::string("((vram - ") + shiftText + ") & 0x007FFFFFu)" : std::string("(vram & 0x007FFFFFu)");
        if (vramShift) logs.push_back(std::string("Codigo enlazado a 2 MiB de su sitio en RAM (desfase ") + shiftText + ")");

        std::ofstream tblOut(recompDir / "func_table.c", std::ios::trunc);
        if (tblOut.is_open())
        {
            tblOut << "#include <stddef.h>\n#include <stdint.h>\n#include \"recomp.h\"\n#include \"funcs.h\"\n\n";
            tblOut << "const uint32_t n64_vram_shift = " << shiftText << ";  // direccion de las funciones menos la de su codigo en RAM\n";
            const int fpuMode = !usesFullFpuRegisters(recompOutputDir) ? 0 : enablesFrPerThread(romBytes) ? 2 : 1;
            tblOut << "const uint8_t n64_fpu_fr1 = " << fpuMode << ";  // 32 registros de FPU independientes (2: solo en los hilos que ponen SR_FR)\n\n";
            for (const auto& kv : entries)
            {
                tblOut << "extern void " << kv.second << "(uint8_t* rdram, recomp_context* ctx);\n";
            }
            tblOut << "\ntypedef struct { uint32_t vram; recomp_func_t* fn; } FuncEntry;\n";
            // fn = 0: varias funciones comparten la direccion; se busca en kOverlays
            std::vector<size_t> shared;  // indices de `entries` que comparten direccion
            tblOut << "static const FuncEntry kFuncTable[] = {\n";
            for (size_t i = 0; i < entries.size();)
            {
                size_t end = i + 1;
                while (end < entries.size() && entries[end].first == entries[i].first) ++end;
                tblOut << "    { 0x" << std::hex << entries[i].first << "u, " << (end - i == 1 ? entries[i].second : std::string("0")) << " },\n";
                if (end - i > 1) for (size_t k = i; k < end; ++k) shared.push_back(k);
                i = end;
            }
            tblOut << "};\n\n";
            tblOut << "static void missing_lookup(uint8_t* r, recomp_context* c) { (void)r; (void)c; }\n";
            if (hasThreadScheduler) tblOut << "const int n64_guest_scheduler = 1;  // osStartThread enganchado\n";
            if (!shared.empty())
            {
                tblOut << "// Overlays que comparten VRAM: se elige la funcion cuyas instrucciones estan en RDRAM\n";
                tblOut << "extern uint8_t* n64_rdram_base;\n";
                tblOut << "typedef struct { uint32_t vram, words, signature; recomp_func_t* fn; } OverlayEntry;\n";
                tblOut << "static const OverlayEntry kOverlays[] = {\n";
                for (size_t k : shared)
                {
                    const auto found = signatures.find(entries[k].second);
                    const FunctionSignature s = found != signatures.end() ? found->second : FunctionSignature{};
                    tblOut << "    { 0x" << std::hex << entries[k].first << "u, 0x" << s.words << "u, 0x" << s.hash << "u, " << entries[k].second << " },\n";
                }
                tblOut << "};\n";
                tblOut << "static recomp_func_t* overlay_lookup(uint32_t vram) {\n"
                          "    const uint32_t* code = (const uint32_t*)(n64_rdram_base + " + physical + ");\n"
                          "    const size_t count = sizeof(kOverlays) / sizeof(kOverlays[0]);\n"
                          "    size_t lo = 0, hi = count;  // primer candidato de la direccion (tabla ordenada)\n"
                          "    while (lo < hi) { const size_t mid = lo + (hi - lo) / 2; if (kOverlays[mid].vram < vram) lo = mid + 1; else hi = mid; }\n"
                          "    for (size_t i = lo; i < count && kOverlays[i].vram == vram; ++i) {\n"
                          "        const OverlayEntry* e = &kOverlays[i];\n"
                          "        if (!e->words || " + physical + " + e->words * 4u > 0x00800000u) continue;\n"
                          "        const uint32_t samples = e->words < 64u ? e->words : 64u;\n"
                          "        uint32_t hash = 2166136261u;\n"
                          "        for (uint32_t s = 0; s < samples; ++s) hash = (hash ^ code[(uint64_t)e->words * s / samples]) * 16777619u;\n"
                          "        if (hash == e->signature) return e->fn;\n"
                          "    }\n"
                          "    return missing_lookup;  // ningun overlay con esa direccion esta cargado\n"
                          "}\n";
            }
            const std::string relocatable = relocatableTables(std::filesystem::path(recompOutputDir) / "symbols.toml", romBytes, interpretedStubs);
            if (!relocatable.empty())
            {
                if (shared.empty()) tblOut << "extern uint8_t* n64_rdram_base;\n";
                tblOut << relocatable;
            }
            const char* const notFound = relocatable.empty() ? "missing_lookup" : "reloc_lookup(target)";
            tblOut << "\nrecomp_func_t* get_function(int32_t vram) {\n";
            tblOut << "    uint32_t target = (uint32_t)vram;\n";
            tblOut << "    size_t lo = 0, hi = sizeof(kFuncTable) / sizeof(kFuncTable[0]);\n";
            tblOut << "    while (lo < hi) {\n";
            tblOut << "        size_t mid = lo + (hi - lo) / 2;\n";
            if (shared.empty()) tblOut << "        if (kFuncTable[mid].vram == target) return kFuncTable[mid].fn;\n";
            else tblOut << "        if (kFuncTable[mid].vram == target) return kFuncTable[mid].fn ? kFuncTable[mid].fn : overlay_lookup(target);\n";
            tblOut << "        if (kFuncTable[mid].vram < target) lo = mid + 1;\n";
            tblOut << "        else hi = mid;\n";
            tblOut << "    }\n";
            // Codigo que se ejecuta en 0x70000000 (GoldenEye, Perfect Dark): el arranque lo pide por su direccion KSEG0
            if (bootWindowCode)
                tblOut << "    if (target >= 0x80000000u && target < 0x80800000u) return get_function((int32_t)(target - 0x10000000u));\n";
            // Direcciones virtuales 0x002xxxxx del codigo enlazado con TLB: su clave en la tabla es la KSEG0 que lleva el desfase
            if (vramShift) tblOut << "    if (target >= 0x400u && target < 0x00800000u) return get_function((int32_t)(target | 0x80000000u));\n";
            tblOut << "    return " << notFound << ";\n";
            tblOut << "}\n";
            // Interprete de respaldo: con codigo cargado en ejecucion, una direccion de la tabla puede contener ya otra cosa
            if (shared.empty() && relocatable.empty()) tblOut << "extern uint8_t* n64_rdram_base;\n";
            tblOut << "\ntypedef struct { uint32_t words, signature; } FuncCheck;\n";
            tblOut << "static const FuncCheck kFuncChecks[] = {\n";
            for (size_t i = 0; i < entries.size();)
            {
                size_t end = i + 1;
                while (end < entries.size() && entries[end].first == entries[i].first) ++end;
                const auto found = signatures.find(entries[i].second);
                const FunctionSignature s = end - i == 1 && found != signatures.end() ? found->second : FunctionSignature{};
                tblOut << "    { 0x" << std::hex << s.words << "u, 0x" << s.hash << "u },\n";
                i = end;
            }
            tblOut << "};\n";
            tblOut << "int n64_patched_code(uint32_t vram, uint32_t bytes);\n";  // codigo que el juego reescribe (main.cpp)
            tblOut << "int n64_function_matches(uint32_t vram) {\n"
                      "    if (vram < 0x80000000u" + std::string(lowCode ? " && vram >= 0x00800000u" : "") + ") return 1;\n"
                      "    size_t lo = 0, hi = sizeof(kFuncTable) / sizeof(kFuncTable[0]);\n"
                      "    while (lo < hi) { const size_t mid = lo + (hi - lo) / 2; if (kFuncTable[mid].vram < vram) lo = mid + 1; else hi = mid; }\n"
                      "    if (lo >= sizeof(kFuncTable) / sizeof(kFuncTable[0]) || kFuncTable[lo].vram != vram || !kFuncTable[lo].fn) return 1;\n"
                      "    const FuncCheck* c = &kFuncChecks[lo];\n"
                      // Codigo en direcciones virtuales bajas: donde esta en la RAM lo dice la TLB
                      "    const uint32_t at = " + (lowCode ? "vram < 0x00800000u ? n64_tlb_lookup(vram) : " + physical : physical) + ";\n"
                      "    if (at >= 0x00800000u) return 1;\n"
                      "    if (c->words && n64_patched_code(" + std::string(lowCode ? "vram < 0x00800000u ? at : vram" : "vram") + ", c->words * 4u)) return 0;\n"
                      "    if (!c->words || at + c->words * 4u > 0x00800000u) return 1;\n"
                      "    const uint32_t* code = (const uint32_t*)(n64_rdram_base + at);\n"
                      "    const uint32_t samples = c->words < 64u ? c->words : 64u;\n"
                      "    uint32_t hash = 2166136261u;\n"
                      "    for (uint32_t s = 0; s < samples; ++s) hash = (hash ^ code[(uint64_t)c->words * s / samples]) * 16777619u;\n"
                      "    return hash == c->signature;\n"
                      "}\n";
            logs.push_back("Tabla de funciones VRAM generada: " + std::to_string(entries.size()) + " entradas.");
        }
    }
        }
    }

    if (!next("Copiando la ROM, el icono y los trucos", 0.94f, 1.0f)) return false;
    std::filesystem::path assetsDir = std::filesystem::path(androidOutDir) / "app" / "src" / "main" / "assets";
std::filesystem::create_directories(assetsDir, ec);
if (ec)
{
logs.push_back("ERROR: No se pudo crear el directorio assets: " + assetsDir.string());
return false;
}
std::filesystem::path sourceFile = std::filesystem::path(recompOutputDir) / "normalized.z64";
std::filesystem::path targetFile = assetsDir / "normalized.z64";
std::filesystem::copy_file(sourceFile, targetFile,
std::filesystem::copy_options::overwrite_existing, ec);
if (ec)
{
logs.push_back("ERROR: No se pudo copiar normalized.z64 a assets/");
return false;
}
logs.push_back("Copiando normalized.z64 a assets/");
}
{
std::string safeGameId = sanitizeIdentifier(header.gameId);
std::string cleanTitle = header.title;
while (!cleanTitle.empty() && std::isspace(static_cast<unsigned char>(cleanTitle.back())))
cleanTitle.pop_back();
if (cleanTitle.empty())
cleanTitle = "N64RecompPort";
logs.push_back("Sanitizando gameId: '" + header.gameId + "' -> '" + safeGameId + "'");
logs.push_back("Titulo del juego: '" + cleanTitle + "'");
if (target == ExportTarget::Windows)
{
    copyGameCheats(templateDir, header.gameId, androidOutDir, logs);
    return finalizeWindowsProject(templateDir, androidOutDir, header, logs);
}
if (!updateGradleFiles(androidOutDir, target == ExportTarget::Quest ? safeGameId + ".quest" : safeGameId, logs))
return false;
logs.push_back("Actualizando settings.gradle y app/build.gradle");
if (!updateManifestLabel(androidOutDir, cleanTitle, logs))
return false;
logs.push_back("Actualizando AndroidManifest.xml");
addGameIcon(templateDir, androidOutDir, header.gameId, logs);
copyGameCheats(templateDir, header.gameId, androidOutDir, logs);
}
logs.push_back("Proyecto Android generado exitosamente en: " + androidOutDir);
return true;
}
bool buildAndroidApk(
const std::string& androidProjectDir,
const std::string& outputApkPath,
const std::string& keystorePath,
const std::string& keyAlias,
const std::string& storePassword,
const std::string& keyPassword,
std::vector<std::string>& logs,
TaskProgress* task)
{
std::error_code ec;
if (!std::filesystem::exists(androidProjectDir, ec))
{
logs.push_back("ERROR: El proyecto Android no existe: " + androidProjectDir);
return false;
}
// Si no se proporcionan credenciales de release, compila automaticamente en modo Debug
// (firmado con el certificado de desarrollo de Android, sin requerir contrasena).
bool useReleaseSigning = !keystorePath.empty() && !storePassword.empty() &&
std::filesystem::exists(keystorePath, ec);
std::string gradleTask = useReleaseSigning ? "assembleRelease" : "assembleDebug --build-cache -Dorg.gradle.workers.max=4";
std::string apkSrc = useReleaseSigning
? (std::filesystem::path(androidProjectDir) / "app" / "build" / "outputs" / "apk" / "release" / "app-release.apk").string()
: (std::filesystem::path(androidProjectDir) / "app" / "build" / "outputs" / "apk" / "debug" / "app-debug.apk").string();
logs.push_back("Iniciando compilacion Gradle (" + gradleTask + ") en: " + androidProjectDir);
if (useReleaseSigning)
{
if (!writeKeystoreProperties(androidProjectDir, keystorePath, storePassword,
keyAlias.empty() ? "key0" : keyAlias,
keyPassword.empty() ? storePassword : keyPassword, logs))
{
return false;
}
logs.push_back("Escribiendo keystore.properties para firma Release.");
}
else
{
logs.push_back("Sin contrasena/keystore especificado: usando firma automatica Debug (sin contrasena).");
}
std::string cachedGradle = findCachedGradleBat();
std::string gradleExe = cachedGradle.empty() ? std::string("gradlew.bat") : (std::string(1, (char)34) + cachedGradle + std::string(1, (char)34));
logs.push_back("Ejecutando: " + gradleExe + " " + gradleTask);
SECURITY_ATTRIBUTES sa;
sa.nLength = sizeof(SECURITY_ATTRIBUTES);
sa.bInheritHandle = TRUE;
sa.lpSecurityDescriptor = nullptr;
HANDLE hRead = nullptr;
HANDLE hWrite = nullptr;
if (!CreatePipe(&hRead, &hWrite, &sa, 0))
{
logs.push_back("ERROR: No se pudo crear el pipe para Gradle (WinError: " + std::to_string(GetLastError()) + ").");
return false;
}
SetHandleInformation(hRead, HANDLE_FLAG_INHERIT, 0);
STARTUPINFOA startupInfo;
ZeroMemory(&startupInfo, sizeof(startupInfo));
startupInfo.cb = sizeof(startupInfo);
startupInfo.dwFlags = STARTF_USESHOWWINDOW | STARTF_USESTDHANDLES;
startupInfo.wShowWindow = SW_HIDE;
startupInfo.hStdOutput = hWrite;
startupInfo.hStdError = hWrite;
// --console=plain: una linea por tarea, que es lo que sigue GradleProgress
std::string cmdLine = "cmd.exe /c " + gradleExe + " " + gradleTask + " --no-daemon --console=plain";
if (taskCancelled(task))
{
CloseHandle(hWrite);
CloseHandle(hRead);
logs.push_back("Compilacion cancelada.");
return false;
}
GradleProgress progress(androidProjectDir, task);
// El trabajo agrupa cmd, Java, CMake, ninja y clang: asi se pueden detener todos a la vez al cancelar
HANDLE job = CreateJobObjectA(nullptr, nullptr);
PROCESS_INFORMATION processInfo;
ZeroMemory(&processInfo, sizeof(processInfo));
if (!CreateProcessA(nullptr, cmdLine.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW | CREATE_SUSPENDED, nullptr,
androidProjectDir.c_str(), &startupInfo, &processInfo))
{
if (job) CloseHandle(job);
logs.push_back("ERROR: No se pudo lanzar Gradle (WinError: " + std::to_string(GetLastError()) + ").");
CloseHandle(hWrite);
CloseHandle(hRead);
return false;
}
const bool inJob = job && AssignProcessToJobObject(job, processInfo.hProcess);
ResumeThread(processInfo.hThread);
CloseHandle(hWrite);
std::string pending;
char buffer[4096];
DWORD bytesRead = 0;
// Sin quedarse bloqueado en ReadFile: hay que atender a la cancelacion aunque Gradle calle
for (;;)
{
if (taskCancelled(task)) break;
progress.poll();
DWORD available = 0;
if (!PeekNamedPipe(hRead, nullptr, 0, nullptr, &available, nullptr)) break;
if (!available)
{
if (WaitForSingleObject(processInfo.hProcess, 100) == WAIT_TIMEOUT) continue;
if (!PeekNamedPipe(hRead, nullptr, 0, nullptr, &available, nullptr) || !available) break;
}
if (!ReadFile(hRead, buffer, sizeof(buffer) - 1, &bytesRead, nullptr) || bytesRead == 0) break;
buffer[bytesRead] = '\0';
pending += buffer;
size_t pos = 0;
while ((pos = pending.find('\n')) != std::string::npos)
{
std::string line = pending.substr(0, pos);
if (!line.empty() && line.back() == '\r')
line.pop_back();
if (!line.empty())
{
logs.push_back(line);
progress.line(line);
}
pending.erase(0, pos + 1);
}
}
if (!pending.empty())
logs.push_back(pending);
CloseHandle(hRead);
if (taskCancelled(task) && WaitForSingleObject(processInfo.hProcess, 0) == WAIT_TIMEOUT)
{
if (inJob) TerminateJobObject(job, 1);
else TerminateProcess(processInfo.hProcess, 1);
WaitForSingleObject(processInfo.hProcess, 5000);
CloseHandle(processInfo.hProcess);
CloseHandle(processInfo.hThread);
if (job) CloseHandle(job);
logs.push_back("Compilacion cancelada.");
return false;
}
WaitForSingleObject(processInfo.hProcess, INFINITE);
DWORD exitCode = 0;
GetExitCodeProcess(processInfo.hProcess, &exitCode);
CloseHandle(processInfo.hProcess);
CloseHandle(processInfo.hThread);
if (job) CloseHandle(job);
if (exitCode != 0)
{
logs.push_back("ERROR: Gradle termino con codigo de salida: " + std::to_string(exitCode));
return false;
}
if (!copyApk(apkSrc, outputApkPath, logs))
{
return false;
}
logs.push_back("APK compilado exitosamente en: " + outputApkPath);
return true;
}

// ---- Windows (.exe): herramientas y compilacion con MSVC ---------------------------------------------
namespace
{
    // Ejecuta una linea de comandos oculta y entrega su salida (sin cancelacion: para consultas cortas como vswhere)
    std::string captureOutput(const std::string& commandLine)
    {
        SECURITY_ATTRIBUTES sa{ sizeof(sa), nullptr, TRUE };
        HANDLE read = nullptr, write = nullptr;
        if (!CreatePipe(&read, &write, &sa, 0)) return {};
        SetHandleInformation(read, HANDLE_FLAG_INHERIT, 0);
        STARTUPINFOA startup{};
        startup.cb = sizeof(startup);
        startup.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
        startup.wShowWindow = SW_HIDE;
        startup.hStdOutput = write; startup.hStdError = write;
        std::string cmd = commandLine;
        PROCESS_INFORMATION process{};
        std::string output;
        if (CreateProcessA(nullptr, cmd.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &startup, &process))
        {
            CloseHandle(write);
            char buffer[1024];
            DWORD got = 0;
            while (ReadFile(read, buffer, sizeof(buffer), &got, nullptr) && got) output.append(buffer, got);
            WaitForSingleObject(process.hProcess, 10000);
            CloseHandle(process.hProcess); CloseHandle(process.hThread);
        }
        else CloseHandle(write);
        CloseHandle(read);
        while (!output.empty() && (output.back() == '\n' || output.back() == '\r' || output.back() == ' ')) output.pop_back();
        return output;
    }

    // Ejecuta una orden con la salida capturada linea a linea; -1 no se pudo lanzar, -2 cancelada, si no el codigo de salida
    int runLogged(const std::string& commandLine, const std::string& workDir, TaskProgress* task,
                  const std::function<void(const std::string&)>& onLine)
    {
        SECURITY_ATTRIBUTES sa{ sizeof(sa), nullptr, TRUE };
        HANDLE read = nullptr, write = nullptr;
        if (!CreatePipe(&read, &write, &sa, 0)) return -1;
        SetHandleInformation(read, HANDLE_FLAG_INHERIT, 0);
        STARTUPINFOA startup{};
        startup.cb = sizeof(startup);
        startup.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
        startup.wShowWindow = SW_HIDE;
        startup.hStdOutput = write; startup.hStdError = write;
        std::string cmd = commandLine;
        HANDLE job = CreateJobObjectA(nullptr, nullptr);  // cmake, MSBuild y cl se detienen juntos al cancelar
        PROCESS_INFORMATION process{};
        if (!CreateProcessA(nullptr, cmd.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW | CREATE_SUSPENDED, nullptr, workDir.c_str(), &startup, &process))
        {
            if (job) CloseHandle(job);
            CloseHandle(write); CloseHandle(read);
            return -1;
        }
        const bool inJob = job && AssignProcessToJobObject(job, process.hProcess);
        ResumeThread(process.hThread);
        CloseHandle(write);
        std::string pending;
        char buffer[4096];
        bool cancelled = false;
        for (;;)
        {
            if (taskCancelled(task)) { cancelled = true; break; }
            DWORD available = 0;
            if (!PeekNamedPipe(read, nullptr, 0, nullptr, &available, nullptr)) break;
            if (!available)
            {
                if (WaitForSingleObject(process.hProcess, 100) == WAIT_TIMEOUT) continue;
                if (!PeekNamedPipe(read, nullptr, 0, nullptr, &available, nullptr) || !available) break;
            }
            DWORD got = 0;
            if (!ReadFile(read, buffer, sizeof(buffer) - 1, &got, nullptr) || got == 0) break;
            pending.append(buffer, got);
            size_t at;
            while ((at = pending.find('\n')) != std::string::npos)
            {
                std::string line = pending.substr(0, at);
                if (!line.empty() && line.back() == '\r') line.pop_back();
                if (!line.empty()) onLine(line);
                pending.erase(0, at + 1);
            }
        }
        if (!pending.empty()) onLine(pending);
        CloseHandle(read);
        int code = 0;
        if (cancelled)
        {
            if (inJob) TerminateJobObject(job, 1); else TerminateProcess(process.hProcess, 1);
            WaitForSingleObject(process.hProcess, 5000);
            code = -2;
        }
        else
        {
            WaitForSingleObject(process.hProcess, INFINITE);
            DWORD exitCode = 0;
            GetExitCodeProcess(process.hProcess, &exitCode);
            code = (int)exitCode;
        }
        CloseHandle(process.hProcess); CloseHandle(process.hThread);
        if (job) CloseHandle(job);
        return code;
    }
}

std::string findVisualStudioCpp()
{
    std::string base;
    for (const char* variable : { "ProgramFiles(x86)", "ProgramFiles" })
    {
        const char* value = std::getenv(variable);
        if (!value) continue;
        const std::filesystem::path vswhere = std::filesystem::path(value) / "Microsoft Visual Studio" / "Installer" / "vswhere.exe";
        std::error_code ec;
        if (!std::filesystem::exists(vswhere, ec)) continue;
        const std::string path = captureOutput("\"" + vswhere.string() + "\" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath");
        if (!path.empty()) return path.substr(0, path.find('\n'));
    }
    return {};
}

std::string findCmakeExe()
{
    char found[MAX_PATH] = {};
    if (SearchPathA(nullptr, "cmake.exe", nullptr, MAX_PATH, found, nullptr)) return found;
    std::error_code ec;
    for (const char* variable : { "ProgramFiles", "ProgramFiles(x86)" })
        if (const char* value = std::getenv(variable))
        {
            const std::filesystem::path candidate = std::filesystem::path(value) / "CMake" / "bin" / "cmake.exe";
            if (std::filesystem::exists(candidate, ec)) return candidate.string();
        }
    const std::string vs = findVisualStudioCpp();  // el CMake que trae Visual Studio
    if (!vs.empty())
    {
        const std::filesystem::path candidate = std::filesystem::path(vs) / "Common7" / "IDE" / "CommonExtensions" / "Microsoft" / "CMake" / "CMake" / "bin" / "cmake.exe";
        if (std::filesystem::exists(candidate, ec)) return candidate.string();
    }
    return {};
}

bool buildWindowsExe(const std::string& projectDirArg, const std::string& outDirArg, const std::string& gameId,
                     std::vector<std::string>& logs, TaskProgress* task)
{
    namespace fs = std::filesystem;
    std::error_code ec;
    // Rutas absolutas: cmake se lanza desde la carpeta del proyecto
    const std::string projectDir = fs::absolute(projectDirArg, ec).string(), outDir = fs::absolute(outDirArg, ec).string();
    if (!fs::exists(fs::path(projectDir) / "CMakeLists.txt", ec))
    {
        logs.push_back("ERROR: El proyecto de Windows no existe: " + projectDir);
        return false;
    }
    const std::string cmake = findCmakeExe();
    if (cmake.empty()) { logs.push_back("ERROR: No se encuentra cmake.exe: instala CMake y añádelo al PATH."); return false; }
    if (findVisualStudioCpp().empty())
    {
        logs.push_back("ERROR: No se encuentra Visual Studio con las herramientas de C++ (MSVC).");
        return false;
    }
    std::string id;  // como el nombre del APK: letras y numeros, sin cambiar mayusculas
    for (char c : gameId) if (std::isalnum(static_cast<unsigned char>(c))) id.push_back(c);
    if (id.empty()) id = "N64PORT";
    const fs::path project(projectDir), build = project / "build";
    size_t sources = 0;
    for (const auto& entry : fs::directory_iterator(project / "src" / "recomp", ec)) sources += entry.path().extension() == ".c";
    const size_t total = sources + 10;  // los archivos C del juego y los del motor

    std::vector<std::string> output;
    size_t compiled = 0;
    const auto collect = [&](const std::string& line) {
        output.push_back(line);
        // MSBuild escribe un nombre de archivo por cada unidad que compila
        const size_t dot = line.find_last_of('.');
        if (dot != std::string::npos && line.find(' ', line.find_first_not_of(' ')) == std::string::npos &&
            (line.compare(dot, std::string::npos, ".c") == 0 || line.compare(dot, std::string::npos, ".cpp") == 0))
            taskAdvance(task, (std::min)(0.98, static_cast<double>(++compiled) / static_cast<double>(total)));
    };
    const auto fail = [&](const char* what, int code) {
        if (code == -2) { logs.push_back("Compilacion cancelada."); return false; }
        logs.push_back(std::string("ERROR: ") + what + (code == -1 ? ": no se pudo lanzar cmake." : " (codigo " + std::to_string(code) + ")."));
        size_t shown = 0;
        for (size_t i = output.size(); i-- > 0 && shown < 60;)  // las ultimas lineas con errores
            if (output[i].find("error") != std::string::npos || output[i].find("Error") != std::string::npos) { logs.push_back(output[i]); ++shown; }
        if (!shown) for (size_t i = output.size() > 40 ? output.size() - 40 : 0; i < output.size(); ++i) logs.push_back(output[i]);
        return false;
    };

    taskStep(task, "Configurando el proyecto de Windows (CMake)", 0.0f, 0.05f);
    logs.push_back("Configurando con CMake: " + cmake);
    int code = runLogged("\"" + cmake + "\" -S \"" + projectDir + "\" -B \"" + build.string() + "\" -A x64 -DGAME_ID=" + id, projectDir, task, collect);
    if (code != 0) return fail("CMake no pudo configurar el proyecto", code);

    output.clear();
    taskStep(task, "Compilando el juego con MSVC (Release)", 0.05f, 1.0f);
    logs.push_back("Compilando con MSVC (Release): " + std::to_string(sources) + " archivos de juego");
    const unsigned jobs = std::max(1u, std::thread::hardware_concurrency() * 85u / 100u); code = runLogged("\"" + cmake + "\" --build \"" + build.string() + "\" --config Release --parallel " + std::to_string(jobs) + " -- /p:CL_MPCount=" + std::to_string(jobs), projectDir, task, collect);
    if (code != 0) return fail("La compilacion con MSVC fallo", code);

    const fs::path exe = build / "Release" / (id + ".exe");
    if (!fs::exists(exe, ec)) { logs.push_back("ERROR: No se genero " + exe.string()); return false; }
    taskStep(task, "Copiando el .exe y sus recursos", 0.0f, 1.0f);
    fs::create_directories(outDir, ec);
    // Solo se sustituye lo que genera esta compilacion: `data` (partidas, estados y ajustes) y `mods` son del jugador
    fs::remove(fs::path(outDir) / (id + ".exe"), ec);
    if (ec) { logs.push_back("ERROR: No se pudo sustituir el .exe (cierra el juego y vuelve a compilar): " + ec.message()); return false; }
    fs::remove_all(fs::path(outDir) / "assets", ec);
    fs::copy_file(exe, fs::path(outDir) / (id + ".exe"), fs::copy_options::overwrite_existing, ec);
    if (ec) { logs.push_back("ERROR: No se pudo copiar el .exe: " + ec.message()); return false; }
    fs::copy(project / "assets", fs::path(outDir) / "assets", fs::copy_options::recursive | fs::copy_options::overwrite_existing, ec);
    if (ec) { logs.push_back("ERROR: No se pudieron copiar los recursos: " + ec.message()); return false; }
    logs.push_back("Juego para Windows listo: " + (fs::path(outDir) / (id + ".exe")).string());
    return true;
}

// ---- ADB: dispositivos e instalacion directa -----------------------------------------------------------
std::string findAdbExe(const std::string& appDir)
{
    namespace fs = std::filesystem;
    std::error_code ec;
    // La misma ruta del SDK que usan los proyectos exportados (templates/android_ndk/local.properties)
    std::ifstream in(fs::path(appDir) / "templates" / "android_ndk" / "local.properties");
    std::string line;
    while (std::getline(in, line))
    {
        if (line.rfind("sdk.dir", 0) != 0) continue;
        const size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        std::string value;
        for (size_t i = eq + 1; i < line.size(); ++i)
        {
            if (line[i] == '\\' && i + 1 < line.size()) ++i;  // \\ y \: de Android Studio
            value += line[i];
        }
        while (!value.empty() && (value.back() == ' ' || value.back() == '\r')) value.pop_back();
        const fs::path adb = fs::path(value) / "platform-tools" / "adb.exe";
        if (fs::exists(adb, ec)) return adb.string();
    }
    for (const char* variable : { "ANDROID_HOME", "ANDROID_SDK_ROOT" })
        if (const char* value = std::getenv(variable))
        {
            const fs::path adb = fs::path(value) / "platform-tools" / "adb.exe";
            if (fs::exists(adb, ec)) return adb.string();
        }
    char found[MAX_PATH] = {};
    if (SearchPathA(nullptr, "adb.exe", nullptr, MAX_PATH, found, nullptr)) return found;
    return {};
}

bool listAdbDevices(const std::string& adb, std::vector<AdbDevice>& devices, std::string& error)
{
    devices.clear();
    error.clear();
    if (adb.empty()) { error = "No se encuentra adb.exe"; return false; }
    const std::string text = captureOutput("\"" + adb + "\" devices -l");
    if (text.find("List of devices attached") == std::string::npos) { error = "adb no respondio"; return false; }
    std::istringstream lines(text);
    std::string line;
    bool body = false;
    while (std::getline(lines, line))
    {
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
        if (!body) { body = line.find("List of devices attached") != std::string::npos; continue; }
        if (line.empty() || line[0] == '*') continue;  // "* daemon started successfully"
        std::istringstream words(line);
        AdbDevice device;
        words >> device.serial >> device.state;
        std::string token, product;
        while (words >> token)
        {
            if (token.rfind("model:", 0) == 0) device.model = token.substr(6);
            else if (token.rfind("product:", 0) == 0) product = token.substr(8);
        }
        if (device.model.empty()) device.model = product;
        std::replace(device.model.begin(), device.model.end(), '_', ' ');
        if (device.model.empty()) device.model = device.serial;
        if (!device.serial.empty() && !device.state.empty()) devices.push_back(device);
    }
    return true;
}

std::string androidPackageName(const std::string& gameId, ExportTarget target)
{
    return "com.n64recomp." + sanitizeIdentifier(gameId) + (target == ExportTarget::Quest ? ".quest" : "");
}

bool adbInstallApk(const std::string& adb, const std::string& serial, const std::string& apk, std::vector<std::string>& logs, TaskProgress* task)
{
    std::error_code ec;
    if (!std::filesystem::exists(apk, ec)) { logs.push_back("ERROR: No existe el APK: " + apk); return false; }
    logs.push_back("Instalando " + apk + " en " + serial);
    bool success = false;
    const int code = runLogged("\"" + adb + "\" -s " + serial + " install -r \"" + apk + "\"", std::filesystem::path(apk).parent_path().string(), task,
                               [&](const std::string& line) {
                                   logs.push_back(line);
                                   if (line.find("Success") != std::string::npos) success = true;
                               });
    if (code == -2) { logs.push_back("Instalacion cancelada."); return false; }
    if (code != 0 || !success) { logs.push_back("ERROR: adb no pudo instalar el APK (codigo " + std::to_string(code) + ")."); return false; }
    return true;
}

bool adbLaunchApp(const std::string& adb, const std::string& serial, const std::string& package, std::vector<std::string>& logs)
{
    logs.push_back("Abriendo " + package + " en " + serial);
    const std::string output = captureOutput("\"" + adb + "\" -s " + serial + " shell monkey -p " + package + " -c android.intent.category.LAUNCHER 1");
    logs.push_back(output);
    if (output.find("Events injected: 1") == std::string::npos)
    {
        logs.push_back("ERROR: No se pudo abrir la app: " + package);
        return false;
    }
    return true;
}
