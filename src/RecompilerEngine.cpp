#include "RecompilerEngine.h"
#include "RomAnalyzer.h"
#include "TaskProgress.h"

#include <windows.h>
#include <fstream>
#include <sstream>
#include <filesystem>
#include <algorithm>
#include <vector>
#include <set>
#include <map>
#include <regex>
#include <cctype>
#include <functional>

namespace
{
    const std::string kThirdPartyExe = "third_party/N64Recomp/build/Release/N64Recomp.exe";

    size_t truncateAtLastCompleteFunction(const std::string& content)
    {
        size_t bestClose = std::string::npos;
        for (size_t i = 0; i + 11 <= content.size(); ++i)
        {
            if (content.compare(i, 11, "RECOMP_FUNC") != 0)
                continue;

            size_t braceOpen = content.find('{', i + 11);
            if (braceOpen == std::string::npos)
                continue;

            int depth = 0;
            size_t braceClose = std::string::npos;
            for (size_t k = braceOpen; k < content.size(); ++k)
            {
                if (content[k] == '{') depth++;
                else if (content[k] == '}')
                {
                    depth--;
                    if (depth == 0) { braceClose = k; break; }
                }
            }

            if (braceClose != std::string::npos)
            {
                bestClose = braceClose + 1;
                i = braceClose;
            }
        }
        return bestClose;
    }

    // ---- Funciones grandes -------------------------------------------------------------------
    // La compilacion de N64Recomp en third_party/N64Recomp/build descarta SIN AVISAR las funciones
    // de mas de 400 instrucciones. Se recompilan una a una con una build sin ese limite.
    const size_t kMainRecompMaxInstructions = 400;
    const std::string kFallbackExe = "third_party/N64Recomp/build_dbg/Debug/N64Recomp.exe";

    std::filesystem::path findExecutable(const std::vector<std::filesystem::path>& candidates)
    {
        for (const auto& candidate : candidates)
        {
            std::error_code ec;
            if (std::filesystem::exists(candidate, ec)) return std::filesystem::weakly_canonical(candidate, ec);
        }
        return {};
    }

    std::string forwardSlashes(const std::filesystem::path& p)
    {
        std::string s = p.string();
        std::replace(s.begin(), s.end(), '\\', '/');
        return s;
    }

    std::string readFile(const std::filesystem::path& p)
    {
        std::ifstream in(p, std::ios::binary);
        std::string s((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        s.erase(std::remove(s.begin(), s.end(), '\r'), s.end());
        return s;
    }

    // La build de depuracion de N64Recomp abre un aviso modal ("Debug Assertion Failed") cuando falla con una
    // funcion, y se queda esperando una respuesta. Se ejecuta en un escritorio propio, que no se ve, y en cuanto
    // aparece un aviso se cierra el proceso (esa funcion queda sin recompilar)
    struct QuietDesktop
    {
        char name[24] = "N64RecompStudioOculto";
        HDESK handle = CreateDesktopA(name, nullptr, nullptr, 0, GENERIC_ALL, nullptr);
        ~QuietDesktop() { if (handle) CloseDesktop(handle); }
    };

    QuietDesktop& quietDesktop()
    {
        static QuietDesktop desktop;
        return desktop;
    }

    bool showsDialog(DWORD processId)
    {
        struct Search { DWORD processId; bool found; } search{ processId, false };
        const WNDENUMPROC check = [](HWND window, LPARAM param) -> BOOL {
            Search& s = *reinterpret_cast<Search*>(param);
            DWORD owner = 0;
            char type[16] = {};
            GetWindowThreadProcessId(window, &owner);
            if (owner == s.processId && GetClassNameA(window, type, sizeof(type)) && std::string(type) == "#32770") s.found = true;
            return s.found ? FALSE : TRUE;
        };
        if (quietDesktop().handle) EnumDesktopWindows(quietDesktop().handle, check, reinterpret_cast<LPARAM>(&search));
        else EnumWindows(check, reinterpret_cast<LPARAM>(&search));
        return search.found;
    }

    // CreateProcess sin ventanas ni avisos de error de Windows
    BOOL startQuiet(std::string& commandLine, const char* workDir, STARTUPINFOA& si, PROCESS_INFORMATION& pi)
    {
        if (quietDesktop().handle) si.lpDesktop = quietDesktop().name;
        const UINT mode = SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);  // el hijo lo hereda
        const BOOL started = CreateProcessA(nullptr, commandLine.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW,
                                            nullptr, workDir, &si, &pi);
        SetErrorMode(mode);
        return started;
    }

    // Espera al proceso; false si hubo que cerrarlo (plazo agotado, aviso de error o tarea cancelada).
    // `tick` se llama de vez en cuando mientras sigue en marcha
    bool waitQuiet(const PROCESS_INFORMATION& pi, DWORD timeoutMs, const TaskProgress* task = nullptr,
                   const std::function<void()>& tick = {})
    {
        const ULONGLONG deadline = GetTickCount64() + timeoutMs;
        while (GetTickCount64() < deadline)
        {
            if (WaitForSingleObject(pi.hProcess, 100) != WAIT_TIMEOUT) return true;
            if (taskCancelled(task) || showsDialog(pi.dwProcessId)) break;
            if (tick) tick();
        }
        TerminateProcess(pi.hProcess, 1);
        WaitForSingleObject(pi.hProcess, 2000);
        return false;
    }

    void runHidden(const std::filesystem::path& exe, const std::filesystem::path& config,
                   const std::filesystem::path& workDir, DWORD timeoutMs, const TaskProgress* task)
    {
        std::string commandLine = "\"" + exe.string() + "\" \"" + forwardSlashes(config) + "\"";
        SECURITY_ATTRIBUTES sa{ sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE };
        HANDLE hLog = CreateFileA((workDir / "stdout.log").string().c_str(), GENERIC_WRITE, FILE_SHARE_READ,
                                  &sa, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        STARTUPINFOA si{};
        si.cb = sizeof(si);
        si.dwFlags = STARTF_USESHOWWINDOW | STARTF_USESTDHANDLES;
        si.wShowWindow = SW_HIDE;
        si.hStdOutput = hLog;
        si.hStdError = hLog;
        PROCESS_INFORMATION pi{};
        if (startQuiet(commandLine, workDir.string().c_str(), si, pi))
        {
            waitQuiet(pi, timeoutMs, task);
            CloseHandle(pi.hProcess);
            CloseHandle(pi.hThread);
        }
        if (hLog != INVALID_HANDLE_VALUE) CloseHandle(hLog);
    }

    // Devuelve el bloque RECOMP_FUNC completo de `name`, o vacio si falta o esta truncado
    std::string extractFunction(const std::string& content, const std::string& name)
    {
        const size_t begin = content.find("RECOMP_FUNC void " + name + "(");
        if (begin == std::string::npos) return {};
        size_t end = content.find("RECOMP_FUNC ", begin + 12);
        std::string block = content.substr(begin, end == std::string::npos ? std::string::npos : end - begin);
        while (!block.empty() && (block.back() == '\n' || block.back() == ' ')) block.pop_back();
        const auto opened = std::count(block.begin(), block.end(), '{');
        if (block.empty() || block.back() != '}' || opened != std::count(block.begin(), block.end(), '}')) return {};
        return block + "\n";
    }

    // static_<seccion>_XXXXXXXX (destino fuera del subconjunto compilado) -> func_xxxxxxxx, con el sufijo de la
    // seccion si es un bloque comprimido (el destino esta en la misma seccion)
    void resolveStaticCalls(std::string& code, std::set<std::string>& referenced, const std::string& suffix)
    {
        const std::regex staticName("static_[0-9]+_([0-9A-F]{8})");
        std::string out;
        auto last = code.cbegin();
        for (std::sregex_iterator it(code.begin(), code.end(), staticName), stop; it != stop; ++it)
        {
            std::string lower = (*it)[1].str();
            std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            out.append(last, (*it)[0].first);
            out += "func_" + lower + suffix;
            last = (*it)[0].second;
        }
        out.append(last, code.cend());
        code = std::move(out);

        const std::regex call("(func_[0-9a-f]{8}(?:_[cr][0-9]+)?)\\(rdram, ctx\\)");
        for (std::sregex_iterator it(code.begin(), code.end(), call), stop; it != stop; ++it)
            referenced.insert((*it)[1].str());
    }

    struct TomlEntry { std::string name, sectionHeader, line; uint32_t vram = 0, size = 0; };

    std::vector<TomlEntry> parseSymbols(const std::filesystem::path& path)
    {
        std::vector<TomlEntry> entries;
        std::istringstream in(readFile(path));
        const std::regex function("name = \"(\\w+)\", vram = 0x([0-9a-fA-F]+), size = 0x([0-9a-fA-F]+)");
        std::string line, header;
        while (std::getline(in, line))
        {
            std::smatch m;
            if (line == "[[section]]") header.clear();
            else if (line.rfind("rom", 0) == 0 || line.rfind("vram", 0) == 0 || line.rfind("size", 0) == 0 || line.rfind("name", 0) == 0)
                header += line + "\n";
            else if (std::regex_search(line, m, function))
                entries.push_back({ m[1].str(), header, line,
                                    static_cast<uint32_t>(std::stoul(m[2].str(), nullptr, 16)),
                                    static_cast<uint32_t>(std::stoul(m[3].str(), nullptr, 16)) });
        }
        return entries;
    }

    // Valor de una linea "clave = 0x..." de la cabecera de seccion
    uint32_t sectionValue(const std::string& header, const std::string& key)
    {
        std::smatch m;
        const std::regex line("(^|\n)" + key + " = 0x([0-9a-fA-F]+)");
        return std::regex_search(header, m, line) ? static_cast<uint32_t>(std::stoul(m[2].str(), nullptr, 16)) : 0u;
    }

    // Cabeceras de todas las secciones en su orden y, para las reubicables, su lista de reubicaciones
    struct SectionList { std::vector<std::string> headers; std::map<std::string, std::string> relocs; };

    SectionList parseSections(const std::filesystem::path& path)
    {
        SectionList list;
        std::istringstream in(readFile(path));
        std::string line, header, relocs;
        bool open = false, inRelocs = false;
        auto close = [&]() {
            if (!open) return;
            list.headers.push_back(header);
            if (!relocs.empty()) list.relocs[header] = relocs;
        };
        while (std::getline(in, line))
        {
            if (line == "[[section]]") { close(); header.clear(); relocs.clear(); open = true; inRelocs = false; }
            else if (line.rfind("relocs = [", 0) == 0) { relocs = line + "\n"; inRelocs = true; }
            else if (inRelocs) { relocs += line + "\n"; inRelocs = line != "]"; }
            else if (line.rfind("rom", 0) == 0 || line.rfind("vram", 0) == 0 || line.rfind("size", 0) == 0 || line.rfind("name", 0) == 0)
                header += line + "\n";
        }
        close();
        return list;
    }

    // Entrada de una tabla de overlays llamados por excepcion (Banjo-Tooie): `syscall`, o el `j` que el juego escribe
    // encima, seguido de `addi/xori $t0, $zero, n`. No se traduce: cambia en ejecucion y la atiende el interprete
    bool isOverlayThunkEntry(const TomlEntry& e, const std::vector<uint8_t>& rom)
    {
        const size_t start = sectionValue(e.sectionHeader, "rom") + (e.vram - sectionValue(e.sectionHeader, "vram"));
        if (start + 8 > rom.size()) return false;
        const bool jumps = (rom[start] >> 2) == 2 || ((rom[start] >> 2) == 0 && (rom[start + 3] & 63) == 12);
        return jumps && (rom[start + 4] == 0x20 || rom[start + 4] == 0x38) && rom[start + 5] == 0x08;
    }

    // `cache` Create_Dirty_Exclusive (0x0D) es solo una pista de las copias y del dibujo por CPU: N64Recomp no la admite
    // y la funcion entera acababa en el interprete (Namco Museum 64). Como parche de instruccion queda en `nop`
    std::string createDirtyPatches(const TomlEntry& e, const std::vector<uint8_t>& rom)
    {
        const size_t start = sectionValue(e.sectionHeader, "rom") + (e.vram - sectionValue(e.sectionHeader, "vram"));
        std::string out;
        for (uint32_t off = 0; off + 4 <= e.size && start + off + 4 <= rom.size(); off += 4)
        {
            if ((rom[start + off] >> 2) != 47 || (rom[start + off + 1] & 31) != 13) continue;
            char patch[160];
            std::snprintf(patch, sizeof(patch), "\n[[patches.instruction]]\nfunc = \"%s\"\nvram = 0x%08X\nvalue = 0\n",
                          e.name.c_str(), e.vram + off);
            out += patch;
        }
        return out;
    }

    // Retorno fingido, en ensamblador a mano (World Driver Championship: longitud y normalizado de vectores): `move rd, $ra`,
    // carga en $ra la direccion que sigue a su `jr $ra` y "vuelve" alli, donde acaba con `jr rd` (con `sqrt.s` en el hueco).
    // Traducido, el primer `jr $ra` era el retorno y la raiz se perdia: el velocimetro marcaba la velocidad al cuadrado.
    // Con los tres preparativos y ese salto en `nop` y el `jr rd` como retorno hace lo mismo. La entrada a media rutina, sin
    // preparativos, es otra funcion y conserva su `jr $ra`. `size` sale con lo que ocupa hasta el final de verdad
    std::string fakeReturnPatches(const TomlEntry& e, const std::vector<uint8_t>& rom, uint32_t& size)
    {
        const size_t start = sectionValue(e.sectionHeader, "rom") + (e.vram - sectionValue(e.sectionHeader, "vram"));
        auto word = [&](uint32_t i) {
            const size_t at = start + i * 4u;
            if (at + 4 > rom.size()) return 0u;
            return (static_cast<uint32_t>(rom[at]) << 24) | (static_cast<uint32_t>(rom[at + 1]) << 16) |
                   (static_cast<uint32_t>(rom[at + 2]) << 8) | static_cast<uint32_t>(rom[at + 3]);
        };
        auto links = [](uint32_t w) { return (w >> 26) == 3u || (w & 0xFC1F003Fu) == 0x00000009u; };  // jal, jalr
        std::string out;
        size = e.size;
        for (uint32_t i = 0; i + 3 < e.size / 4; ++i)
        {
            const uint32_t save = word(i), high = word(i + 1), low = word(i + 2), rd = (save >> 11) & 31u;
            if (((save & 0xFFFF07FFu) != 0x03E00025u && (save & 0xFFFF07FFu) != 0x03E00021u) || rd == 0u || rd == 31u) continue;
            if ((high >> 16) != 0x3C1Fu || ((low >> 16) != 0x27FFu && (low >> 16) != 0x37FFu)) continue;
            const uint32_t target = (high << 16) + ((low >> 16) == 0x27FFu
                ? static_cast<uint32_t>(static_cast<int32_t>(static_cast<int16_t>(low & 0xFFFFu))) : (low & 0xFFFFu));
            uint32_t j = i + 3;
            while (j < e.size / 4 && word(j) != 0x03E00008u && !links(word(j))) ++j;
            if (j >= e.size / 4 || word(j) != 0x03E00008u || target != e.vram + (j + 2) * 4u) continue;
            const uint32_t jumpBack = (rd << 21) | 0x08u;
            uint32_t k = j + 2;
            while (k < j + 18 && word(k) != jumpBack && word(k) != 0x03E00008u && !links(word(k))) ++k;
            if (k >= j + 18 || word(k) != jumpBack) continue;
            const std::pair<uint32_t, uint32_t> patches[] = { { i, 0u }, { i + 1, 0u }, { i + 2, 0u }, { j, 0u }, { k, 0x03E00008u } };
            for (const auto& [at, value] : patches)
            {
                char patch[160];
                std::snprintf(patch, sizeof(patch), "\n[[patches.instruction]]\nfunc = \"%s\"\nvram = 0x%08X\nvalue = 0x%08X\n",
                              e.name.c_str(), e.vram + at * 4u, value);
                out += patch;
            }
            size = (std::max)(size, (k + 2) * 4u);
            break;
        }
        return out;
    }

    // Alarga en symbols.toml las rutinas de retorno fingido hasta su `jr` final
    void extendFakeReturns(const std::filesystem::path& symbolsFile, const std::vector<uint8_t>& rom)
    {
        static const std::regex sizeAt("size = 0x[0-9a-fA-F]+");
        std::string text = readFile(symbolsFile);
        bool changed = false;
        for (const TomlEntry& e : parseSymbols(symbolsFile))
        {
            uint32_t size = 0;
            if (fakeReturnPatches(e, rom, size).empty() || size <= e.size) continue;
            const size_t at = text.find(e.line);
            if (at == std::string::npos) continue;
            char longer[24];
            std::snprintf(longer, sizeof(longer), "size = 0x%x", size);
            text.replace(at, e.line.size(), std::regex_replace(e.line, sizeAt, longer));
            changed = true;
        }
        if (changed) std::ofstream(symbolsFile, std::ios::trunc) << text;
    }

    // Escribe symbols.toml/config.toml para compilar solo `target`. Los destinos de sus JAL (y el de su `j` final) se
    // declaran como stubs: asi las llamadas se resuelven por nombre, tambien entre secciones.
    void writeSubset(const TomlEntry& target, const std::vector<TomlEntry>& all, const SectionList& list,
                     const std::vector<uint8_t>& rom, const std::filesystem::path& romFile, const std::filesystem::path& dir,
                     const std::string& tablePatches = std::string())
    {
        std::vector<std::pair<std::string, std::vector<const TomlEntry*>>> sections;
        // Con secciones reubicables el codigo generado las nombra por su posicion: van todas y en su orden
        if (!list.relocs.empty()) for (const std::string& header : list.headers) sections.push_back({ header, {} });
        {
            auto own = std::find_if(sections.begin(), sections.end(), [&](const auto& s) { return s.first == target.sectionHeader; });
            if (own == sections.end()) own = sections.insert(sections.end(), { target.sectionHeader, {} });
            own->second.push_back(&target);
        }
        std::vector<std::string> stubs;
        std::set<uint32_t> added{ target.vram };
        const size_t start = sectionValue(target.sectionHeader, "rom") + (target.vram - sectionValue(target.sectionHeader, "vram"));
        for (size_t off = start; off + 4 <= start + target.size && off + 4 <= rom.size(); off += 4)
        {
            const uint32_t insn = (static_cast<uint32_t>(rom[off]) << 24) | (static_cast<uint32_t>(rom[off + 1]) << 16) |
                                  (static_cast<uint32_t>(rom[off + 2]) << 8) | static_cast<uint32_t>(rom[off + 3]);
            const uint32_t vram = (target.vram & 0xF0000000u) | ((insn & 0x03FFFFFFu) << 2);
            const bool tail = (insn >> 26) == 0x02 && off + 8 == start + target.size && vram - target.vram >= target.size;
            if ((insn >> 26) != 0x03 && !tail) continue;
            // El destino de la propia seccion; si no, todos los candidatos de otras (con dos o mas N64Recomp
            // resuelve la llamada en ejecucion)
            std::vector<const TomlEntry*> callees;
            for (const TomlEntry& c : all)
            {
                if (c.vram != vram) continue;
                if (c.sectionHeader == target.sectionHeader) { callees.assign(1, &c); break; }
                if (callees.size() < 2 && (callees.empty() || callees.back()->sectionHeader != c.sectionHeader)) callees.push_back(&c);
            }
            if (callees.empty() || !added.insert(vram).second) continue;
            for (const TomlEntry* callee : callees)
            {
                auto section = std::find_if(sections.begin(), sections.end(),
                                            [&](const auto& s) { return s.first == callee->sectionHeader; });
                if (section == sections.end()) section = sections.insert(sections.end(), { callee->sectionHeader, {} });
                section->second.push_back(callee);
                stubs.push_back(callee->name);
            }
        }

        std::ofstream symbols(dir / "symbols.toml", std::ios::trunc);
        for (const auto& section : sections)
        {
            symbols << "[[section]]\n" << section.first << "\nfunctions = [\n";
            for (const TomlEntry* e : section.second) symbols << e->line << "\n";
            symbols << "]\n";
            const auto relocs = list.relocs.find(section.first);
            if (relocs != list.relocs.end()) symbols << relocs->second;
            symbols << "\n";
        }

        std::ofstream config(dir / "config.toml", std::ios::trunc);
        config << "[input]\nhas_entrypoint = false\nrom_file_path = \"" << forwardSlashes(romFile)
               << "\"\nsymbols_file_path = \"" << forwardSlashes(dir / "symbols.toml")
               << "\"\noutput_func_path = \"" << forwardSlashes(dir / "c")
               << "\"\nfunctions_per_output_file = 500\nsingle_file_output = false\n";
        if (!stubs.empty())
        {
            config << "\n[patches]\nstubs = [";
            for (const std::string& name : stubs) config << "\"" << name << "\", ";
            config << "]\n";
        }
        uint32_t fakeSize = 0;
        config << createDirtyPatches(target, rom) << fakeReturnPatches(target, rom, fakeSize) << tablePatches;
    }

    // Llamadas (jal) y saltos de cola (j) a direcciones de otra seccion donde no hay ninguna funcion conocida: codigo
    // que el juego carga despues y no se ha recuperado. N64Recomp descartaba entera a quien llama. Declarando dos funciones vacias en esa
    // direccion la llamada queda ambigua y se resuelve en ejecucion por la direccion (get_function). Devuelve sus
    // nombres, que van como stubs
    std::vector<std::string> addLookupTargets(const RomAnalyzer& analyzer, const std::filesystem::path& symbolsFile)
    {
        const std::vector<TomlEntry> symbols = parseSymbols(symbolsFile);
        const std::vector<uint8_t>& rom = analyzer.getRecompRom();
        const auto ranges = analyzer.codeRanges();
        std::set<uint32_t> known, unresolved;
        for (const TomlEntry& e : symbols) known.insert(e.vram);
        for (const TomlEntry& e : symbols)
        {
            bool inCode = false;  // las entradas de fuera del codigo son datos
            for (const auto& r : ranges) inCode = inCode || (e.vram >= r.first && e.vram < r.second);
            if (!inCode) continue;
            const uint32_t start = sectionValue(e.sectionHeader, "vram"), length = sectionValue(e.sectionHeader, "size");
            const uint64_t at = static_cast<uint64_t>(sectionValue(e.sectionHeader, "rom")) + (e.vram - start);
            for (uint32_t off = 0; off + 4 <= e.size && at + off + 4 <= rom.size(); off += 4)
            {
                const size_t i = static_cast<size_t>(at + off);
                if ((rom[i] >> 2) != 3 && (rom[i] >> 2) != 2) continue;  // jal, j
                const uint32_t index = (static_cast<uint32_t>(rom[i] & 3u) << 24) | (static_cast<uint32_t>(rom[i + 1]) << 16) |
                                       (static_cast<uint32_t>(rom[i + 2]) << 8) | rom[i + 3];
                const uint32_t target = ((e.vram + off) & 0xF0000000u) | (index << 2);
                const bool inMemory = (target >= 0x80000400u && target < 0x80800000u) || (target >= 0x70000400u && target < 0x7F800000u);
                if (inMemory && !(target >= start && target - start < length) && !known.count(target)) unresolved.insert(target);
            }
        }
        std::vector<std::string> names;
        std::ofstream out(symbolsFile, std::ios::app);
        for (const uint32_t target : unresolved)
        {
            for (const char* copy : { "a", "b" })
            {
                char name[32], text[256];
                std::snprintf(name, sizeof(name), "lookup_%s_%08x", copy, target);
                std::snprintf(text, sizeof(text), "[[section]]\nrom = 0x1000\nvram = 0x%x\nsize = 0x8\nname = \".%s\"\n\nfunctions = [\n    { name = \"%s\", vram = 0x%x, size = 0x8 },\n]\n\n", target, name, name, target);
                out << text;
                names.push_back(name);
            }
        }
        return names;
    }

    // Funciones del mapa (dentro del codigo detectado) y cuantas tienen cuerpo en los .c generados
    RecompilerEngine::Stats countFunctions(const RomAnalyzer& analyzer, const std::filesystem::path& outDir)
    {
        std::set<std::string> defined, expected;
        std::error_code ec;
        for (const auto& entry : std::filesystem::directory_iterator(outDir, ec))
        {
            if (entry.path().extension() != ".c" || entry.path().filename().string().rfind("funcs_", 0) != 0) continue;
            std::istringstream in(readFile(entry.path()));
            std::string line;
            while (std::getline(in, line))
                if (line.rfind("RECOMP_FUNC void ", 0) == 0) defined.insert(line.substr(17, line.find('(') - 17));
        }
        const auto ranges = analyzer.codeRanges();
        for (const TomlEntry& e : parseSymbols(outDir / "symbols.toml"))
        {
            if (e.name.rfind("func_", 0) != 0) continue;
            bool inCode = ranges.empty();
            for (const auto& r : ranges) inCode = inCode || (e.vram >= r.first && e.vram < r.second);
            if (inCode) expected.insert(e.name);
        }
        RecompilerEngine::Stats stats;
        stats.functions = expected.size();
        for (const std::string& name : expected) stats.compiled += defined.count(name);
        return stats;
    }

    // Borra la salida a medias de una recompilacion cancelada
    bool discardCancelled(const std::filesystem::path& outDir, std::vector<std::string>& logs)
    {
        std::error_code ec;
        std::filesystem::remove_all(outDir, ec);
        logs.push_back("Recompilacion cancelada.");
        return false;
    }

    // ROM que lee N64Recomp: con bloques comprimidos, la imagen ampliada
    std::filesystem::path recompRomPath(const RomAnalyzer& analyzer, const std::filesystem::path& outDir)
    {
        return outDir / (analyzer.hasCompressedSections() ? "recomp_rom.z64" : "normalized.z64");
    }

    // Juegos con codigo en 0x70000000: sus tablas de saltos estan en el segmento de datos (KSEG0), a 256 MB de
    // distancia, y el recompilador no puede alcanzarlas. Para recompilar una funcion suelta se presentan esas
    // secciones en la direccion KSEG0 equivalente: los nombres, que son lo unico que pasa al codigo, no cambian
    void aliasPagedCode(std::vector<TomlEntry>& symbols, SectionList& list, std::vector<uint8_t>& rom,
                        uint32_t dataVram, const std::vector<uint8_t>& data)
    {
        auto shifted = [](const std::string& text) {
            static const std::regex vram("vram = 0x(7[0-9a-fA-F]{7})");
            std::smatch m;
            if (!std::regex_search(text, m, vram)) return text;
            char value[16];
            std::snprintf(value, sizeof(value), "%x", static_cast<uint32_t>(std::stoul(m[1].str(), nullptr, 16)) + 0x10000000u);
            return text.substr(0, m.position(1)) + value + text.substr(m.position(1) + m.length(1));
        };
        for (TomlEntry& e : symbols)
        {
            if (e.vram < 0x70000000u || e.vram >= 0x80000000u) { e.sectionHeader = shifted(e.sectionHeader); continue; }
            e.vram += 0x10000000u;
            e.line = shifted(e.line);
            e.sectionHeader = shifted(e.sectionHeader);
        }
        for (std::string& header : list.headers) header = shifted(header);
        // La seccion de arranque empieza en ROM 0x1000: los datos van a su distancia en memoria desde ahi, y sus
        // punteros a codigo de arranque se trasladan igual
        const size_t at = 0x1000u + static_cast<size_t>(dataVram - 0x80000400u);
        if (dataVram < 0x80000400u || at + data.size() > 0x01000000u) return;
        if (rom.size() < at + data.size()) rom.resize(at + data.size(), 0);
        std::copy(data.begin(), data.end(), rom.begin() + at);
        for (size_t off = at; off + 4 <= at + data.size(); off += 4)
            if (rom[off] == 0x70 && rom[off + 1] < 0x80) rom[off] = 0x80;
    }

    // Un `j` al epilogo mas alla del final deducido deja la funcion cortada ("Unhandled branch ... to 0x..."): se
    // alarga hasta el primer `jr ra` que deja dentro todos sus saltos. false si el fallo es otro
    bool extendToBranchTarget(TomlEntry& e, const std::string& log, const std::vector<uint8_t>& rom)
    {
        static const std::regex branch(R"(Unhandled branch in (\w+) at 0x[0-9A-Fa-f]+ to 0x([0-9A-Fa-f]+))");
        static const std::regex romAt("rom = 0x([0-9a-fA-F]+)"), vramAt("vram = 0x([0-9a-fA-F]+)"), sizeAt("size = 0x[0-9a-fA-F]+");
        std::smatch m, r, v;
        // Con el programa en direcciones bajas tambien el aviso previo: una funcion partida justo en el destino de su salto
        static const std::regex outside(R"(Function (\w+) is branching outside of the function \(to 0x([0-9A-Fa-f]+)\))");
        const bool found = std::regex_search(log, m, branch) || (e.vram < 0x00800000u && std::regex_search(log, m, outside));
        if (!found || m[1].str() != e.name) return false;
        const uint32_t target = static_cast<uint32_t>(std::stoul(m[2].str(), nullptr, 16));
        if (target < e.vram + e.size || target - e.vram > 0x8000u) return false;
        if (!std::regex_search(e.sectionHeader, r, romAt) || !std::regex_search(e.sectionHeader, v, vramAt)) return false;
        const uint64_t base = std::stoull(r[1].str(), nullptr, 16);
        const uint32_t sectionVram = static_cast<uint32_t>(std::stoul(v[1].str(), nullptr, 16));
        auto word = [&](uint32_t at, uint32_t& out) {
            const uint64_t off = base + (at - sectionVram);
            if (off + 4 > rom.size()) return false;
            out = (static_cast<uint32_t>(rom[off]) << 24) | (static_cast<uint32_t>(rom[off + 1]) << 16) |
                  (static_cast<uint32_t>(rom[off + 2]) << 8) | static_cast<uint32_t>(rom[off + 3]);
            return true;
        };
        uint32_t end = e.vram + e.size, farthest = target, at = e.vram;
        for (;;)
        {
            uint32_t insn = 0;
            for (; at < end; at += 4)
            {
                if (!word(at, insn)) return false;
                const uint32_t op = insn >> 26;
                const bool isBranch = op == 1 || (op >= 4 && op <= 7) || (op >= 20 && op <= 23) || (op == 17 && ((insn >> 21) & 31u) == 8);
                uint32_t to = 0;
                if (isBranch) to = at + 4 + static_cast<uint32_t>(static_cast<int32_t>(static_cast<int16_t>(insn & 0xFFFFu)) * 4);
                else if (op == 2) to = (e.vram < 0x00800000u ? 0u : 0x80000000u) | ((insn & 0x03FFFFFFu) << 2);
                if (to > farthest && to - e.vram <= 0x8000u) farthest = to;
            }
            if (farthest < end) break;
            for (end = farthest; ; end += 4)
            {
                if (!word(end, insn) || end - e.vram > 0x8000u) return false;
                if (insn == 0x03E00008u) break;
            }
            end += 8;
        }
        e.size = end - e.vram;
        char text[24];
        std::snprintf(text, sizeof(text), "size = 0x%x", e.size);
        e.line = std::regex_replace(e.line, sizeAt, text);
        return true;
    }

    // Funcion que acaba en un salto de cola (`j` fuera de ella, sin ramas ni tablas pendientes) pero cuyo tamano deducido
    // se trago la rutina siguiente: si no compilo por esa cola, se recorta a lo suyo (Mario Tennis: 4 instrucciones
    // delante de osMapTLB). false si no es ese caso
    bool cutAtTailJump(TomlEntry& e, const std::vector<uint8_t>& rom)
    {
        static const std::regex romAt("rom = 0x([0-9a-fA-F]+)"), vramAt("vram = 0x([0-9a-fA-F]+)"), sizeAt("size = 0x[0-9a-fA-F]+");
        std::smatch r, v;
        if (!std::regex_search(e.sectionHeader, r, romAt) || !std::regex_search(e.sectionHeader, v, vramAt)) return false;
        const uint64_t start = std::stoull(r[1].str(), nullptr, 16) + (e.vram - static_cast<uint32_t>(std::stoul(v[1].str(), nullptr, 16)));
        if (start + e.size > rom.size()) return false;
        for (uint32_t i = 0, farthest = 0; i + 2 < e.size / 4; ++i)
        {
            const uint8_t* b = rom.data() + start + i * 4ull;
            const uint32_t insn = (uint32_t(b[0]) << 24) | (uint32_t(b[1]) << 16) | (uint32_t(b[2]) << 8) | b[3], op = insn >> 26;
            if (op == 0 && (insn & 63u) == 8u) return false;  // `jr`: retorno o tabla de saltos
            const bool branch = op == 1 || (op >= 4 && op <= 7) || (op >= 20 && op <= 23) || (op == 17 && ((insn >> 21) & 31u) == 8);
            const int32_t offset = static_cast<int16_t>(insn & 0xFFFFu);
            if (branch && offset > 0) farthest = (std::max)(farthest, i + 1u + static_cast<uint32_t>(offset));
            if (op != 2 || farthest > i + 1u) continue;
            if ((((insn << 2) - e.vram) & 0x0FFFFFFFu) < e.size) return false;  // salto interno
            e.size = (i + 2u) * 4u;
            char text[24];
            std::snprintf(text, sizeof(text), "size = 0x%x", e.size);
            e.line = std::regex_replace(e.line, sizeAt, text);
            return true;
        }
        return false;
    }

    // Salto condicional a una etiqueta que la funcion no define (N64Recomp lo emite sin avisar cuando el destino queda
    // fuera del final deducido: South Park). Devuelve el destino mas lejano, o 0 si todas estan definidas
    uint32_t undefinedLabelTarget(const std::string& body)
    {
        uint32_t farthest = 0;
        for (size_t at = body.find("goto L_"); at != std::string::npos; at = body.find("goto L_", at + 7))
        {
            const size_t end = body.find(';', at);
            if (end == std::string::npos) break;
            const std::string label = body.substr(at + 5, end - at - 5);
            if (body.find("\n" + label + ":") != std::string::npos) continue;
            const uint32_t target = static_cast<uint32_t>(std::strtoul(label.c_str() + 2, nullptr, 16));
            if (target > farthest) farthest = target;
        }
        return farthest;
    }

    // Genera funcs_large.c con las funciones que la pasada principal omitio: por tamano o porque su final se dedujo
    // antes de tiempo (un retorno temprano) y les quedan saltos fuera
    void recoverOversizedFunctions(const RomAnalyzer& analyzer, const std::filesystem::path& outDir,
                                   const std::filesystem::path& appDir, std::vector<std::string>& logs, TaskProgress* task)
    {
        std::set<std::string> defined;
        std::error_code ec;
        for (const auto& entry : std::filesystem::directory_iterator(outDir, ec))
        {
            const std::string file = entry.path().filename().string();
            if (file.rfind("funcs_", 0) != 0 || entry.path().extension() != ".c") continue;
            std::istringstream in(readFile(entry.path()));
            std::string line;
            while (std::getline(in, line))
                if (line.rfind("RECOMP_FUNC void ", 0) == 0) defined.insert(line.substr(17, line.find('(') - 17));
        }

        const auto ranges = analyzer.codeRanges();
        std::vector<TomlEntry> pending;
        const bool pagedData = !analyzer.getPagedData().empty();
        std::set<std::string> seen;
        const std::vector<TomlEntry> symbols = parseSymbols(outDir / "symbols.toml");
        const SectionList sectionList = parseSections(outDir / "symbols.toml");
        std::set<std::string> cut, outside;  // `outside`: funciones partidas, solo con el programa en direcciones bajas
        {
            const std::string log = readFile(outDir / "n64recomp_stdout.log");
            static const std::regex unhandled(R"(Unhandled branch in (\w+) at )");
            for (std::sregex_iterator it(log.begin(), log.end(), unhandled), end; it != end; ++it) cut.insert((*it)[1].str());
            static const std::regex branching(R"(Function (\w+) is branching outside of the function)");
            for (std::sregex_iterator it(log.begin(), log.end(), branching), end; it != end; ++it) outside.insert((*it)[1].str());
        }
        std::ifstream tailIn(recompRomPath(analyzer, outDir), std::ios::binary);
        const std::vector<uint8_t> tailImage((std::istreambuf_iterator<char>(tailIn)), std::istreambuf_iterator<char>());
        for (TomlEntry e : symbols)
        {
            const bool aliased = pagedData && e.vram >= 0x70000000u && e.vram < 0x70800000u;
            if (defined.count(e.name) || isOverlayThunkEntry(e, tailImage)) continue;
            if (e.vram < 0x00800000u && outside.count(e.name)) cut.insert(e.name);
            const bool shortened = !aliased && !cut.count(e.name) && cutAtTailJump(e, tailImage);
            if ((e.size / 4 <= kMainRecompMaxInstructions && !aliased && !shortened && !cut.count(e.name)) ||
                !seen.insert(e.name).second) continue;
            bool inCode = ranges.empty();
            for (const auto& r : ranges) inCode = inCode || (e.vram >= r.first && e.vram < r.second);
            if (inCode) pending.push_back(e);
        }
        if (pending.empty()) return;

        const std::filesystem::path exe = findExecutable({ appDir / "N64Recomp_full.exe", appDir / kFallbackExe,
                                                           appDir / "../../" / kFallbackExe, std::filesystem::path(kFallbackExe) });
        if (exe.empty())
        {
            logs.push_back("ADVERTENCIA: " + std::to_string(pending.size()) + " funciones de mas de 400 instrucciones quedan SIN recompilar: falta " + kFallbackExe);
            return;
        }

        const std::filesystem::path workRoot = outDir / "_large";
        std::string bodies;
        std::set<std::string> referenced, recovered;
        std::vector<std::string> failed;
        std::vector<TomlEntry> aliasSymbols;
        SectionList aliasList;
        std::vector<uint8_t> aliasRom;
        const std::filesystem::path aliasFile = outDir / "recomp_rom_kseg0.z64";
        if (pagedData)
        {
            aliasSymbols = symbols;
            aliasList = sectionList;
            aliasRom = analyzer.getRecompRom();
            aliasPagedCode(aliasSymbols, aliasList, aliasRom, analyzer.getPagedDataVram(), analyzer.getPagedData());
            std::ofstream(aliasFile, std::ios::binary | std::ios::trunc)
                .write(reinterpret_cast<const char*>(aliasRom.data()), static_cast<std::streamsize>(aliasRom.size()));
        }

        size_t index = 0;
        for (const TomlEntry& e : pending)
        {
            if (taskCancelled(task)) break;
            if (task)
            {
                task->describe("Recuperando funciones grandes o cortadas (" + std::to_string(index + 1) + " de " +
                               std::to_string(pending.size()) + ")");
                task->advance(static_cast<double>(index) / static_cast<double>(pending.size()));
            }
            ++index;
            // Primero tal cual; si falla y es codigo en 0x70000000, otra vez en su direccion KSEG0 equivalente
            const int attempts = pagedData && e.vram >= 0x70000000u && e.vram < 0x70800000u ? 2 : 1;
            std::string body;
            for (int attempt = 0; attempt < attempts && body.empty(); ++attempt)
            {
                const std::filesystem::path dir = workRoot / (e.name + (attempt ? "_kseg0" : ""));
                std::filesystem::create_directories(dir / "c", ec);
                if (attempt)
                {
                    TomlEntry target;
                    for (const TomlEntry& a : aliasSymbols) if (a.name == e.name) { target = a; break; }
                    writeSubset(target, aliasSymbols, aliasList, aliasRom, aliasFile, dir, analyzer.tablePatches(target.name));
                }
                else writeSubset(e, symbols, sectionList, analyzer.getRecompRom(), recompRomPath(analyzer, outDir), dir, analyzer.tablePatches(e.name));
                TomlEntry longer = e;
                for (int stretch = 0; stretch < 2 && body.empty(); ++stretch)
                {
                    runHidden(exe, dir / "config.toml", dir, 200000, task);
                    for (const auto& entry : std::filesystem::directory_iterator(dir / "c", ec))
                        if (body.empty() && entry.path().extension() == ".c") body = extractFunction(readFile(entry.path()), e.name);
                    uint32_t orphan = 0;
                    if (!body.empty() && (orphan = undefinedLabelTarget(body)) >= e.vram + longer.size + (e.vram < 0x00800000u ? 0u : 1u))
                        body.clear();  // salto fuera de la funcion sin etiqueta: se alarga hasta el `jr ra` que lo cubre
                    else orphan = 0;
                    if (!body.empty() || attempt) break;
                    std::ifstream imageIn(recompRomPath(analyzer, outDir), std::ios::binary);  // binario: readFile quita los CR
                    const std::vector<uint8_t> image((std::istreambuf_iterator<char>(imageIn)), std::istreambuf_iterator<char>());
                    char fake[96];
                    std::snprintf(fake, sizeof(fake), "Unhandled branch in %s at 0x0 to 0x%X", e.name.c_str(), orphan);
                    if (!extendToBranchTarget(longer, orphan ? std::string(fake) : readFile(dir / "stdout.log"), image)) break;
                    writeSubset(longer, symbols, sectionList, analyzer.getRecompRom(), recompRomPath(analyzer, outDir), dir, analyzer.tablePatches(longer.name));
                }
            }
            if (body.empty()) { failed.push_back(e.name); continue; }
            resolveStaticCalls(body, referenced, e.name.size() > 13 ? e.name.substr(13) : std::string());
            bodies += body + "\n";
            recovered.insert(e.name);
        }
        std::filesystem::remove_all(workRoot, ec);
        std::filesystem::remove(aliasFile, ec);
        if (taskCancelled(task)) return;

        if (!recovered.empty())
        {
            const std::string signature = "(uint8_t* rdram, recomp_context* ctx);\n";
            referenced.insert(recovered.begin(), recovered.end());
            // Trozos de ~600 KB cortados entre funciones: un solo .c de 13 MB (Harvest Moon 64) tardaba mas de 12 minutos en MSVC;
            // asi /MP los reparte entre nucleos
            std::string largeHeader = "#include \"recomp.h\"\n\n";
            for (const std::string& name : referenced) largeHeader += "void " + name + signature;
            largeHeader += "\n";
            const size_t chunkBytes = 600u * 1024u;
            size_t from = 0, part = 0;
            do
            {
                size_t to = (std::min)(bodies.size(), from + chunkBytes);
                if (to < bodies.size())
                {
                    const size_t cut = bodies.find("\nRECOMP_FUNC ", to);
                    to = cut == std::string::npos ? bodies.size() : cut + 1;
                }
                std::ofstream out(outDir / (part ? "funcs_large_" + std::to_string(part) + ".c" : std::string("funcs_large.c")), std::ios::binary | std::ios::trunc);
                out << largeHeader << bodies.substr(from, to - from);
                from = to;
                ++part;
            } while (from < bodies.size());

            // Declararlas tambien en funcs.h, que la pasada principal no incluyo
            std::string header = readFile(outDir / "funcs.h");
            const size_t tail = header.rfind("#ifdef __cplusplus");
            if (tail != std::string::npos)
            {
                std::string decls;
                for (const std::string& name : recovered) decls += "void " + name + signature;
                header.insert(tail, decls + "\n");
                std::ofstream(outDir / "funcs.h", std::ios::binary | std::ios::trunc) << header;
            }
        }
        logs.push_back("Funciones grandes o cortadas recuperadas: " + std::to_string(recovered.size()) + " de " + std::to_string(pending.size()));
        for (const auto& name : failed) logs.push_back("ADVERTENCIA: no se pudo recompilar " + name);
    }
}

std::string RecompilerEngine::s_lastOutputDir{};

bool RecompilerEngine::recompileRom(
    const RomAnalyzer& analyzer,
    const std::string& outputDir,
    std::vector<std::string>& logs,
    TaskProgress* task,
    Stats* stats)
{
    std::error_code ec;
    std::filesystem::path absOutDir = std::filesystem::weakly_canonical(outputDir, ec);
    if (ec)
    {
        logs.push_back("ERROR: No se pudo resolver el directorio de salida: " + outputDir);
        return false;
    }
    std::string absOutDirStr = absOutDir.string();
    std::replace(absOutDirStr.begin(), absOutDirStr.end(), '\\', '/');

    taskStep(task, "Preparando la ROM", 0.0f, 0.02f);
    std::filesystem::remove_all(absOutDir, ec);
    ec.clear();
    std::filesystem::create_directories(absOutDir, ec);
    if (ec)
    {
        logs.push_back("ERROR: No se pudo crear el directorio: " + absOutDirStr);
        return false;
    }

    const auto& romData = analyzer.getRomData();
    {
        std::ofstream outFile((absOutDir / "normalized.z64").string(), std::ios::binary | std::ios::trunc);
        if (!outFile.is_open())
        {
            logs.push_back("ERROR: No se pudo escribir normalized.z64");
            return false;
        }
        outFile.write(reinterpret_cast<const char*>(romData.data()), static_cast<std::streamsize>(romData.size()));
        outFile.close();
    }
    if (analyzer.hasCompressedSections())
    {
        const auto& image = analyzer.getRecompRom();
        std::ofstream outFile((absOutDir / "recomp_rom.z64").string(), std::ios::binary | std::ios::trunc);
        outFile.write(reinterpret_cast<const char*>(image.data()), static_cast<std::streamsize>(image.size()));
        if (!outFile) { logs.push_back("ERROR: No se pudo escribir recomp_rom.z64"); return false; }
    }

    logs.insert(logs.end(), analyzer.getDetectionLog().begin(), analyzer.getDetectionLog().end());

    taskStep(task, "Generando el mapa de símbolos", 0.02f, 0.15f);
    if (!analyzer.exportToml((absOutDir / "symbols.toml").string(), task))
    {
        if (taskCancelled(task)) return discardCancelled(absOutDir, logs);
        logs.push_back("ERROR: No se pudo exportar symbols.toml");
        return false;
    }

    if (analyzer.imageChanged() && analyzer.hasCompressedSections())
    {
        const auto& image = analyzer.getRecompRom();
        std::ofstream outFile((absOutDir / "recomp_rom.z64").string(), std::ios::binary | std::ios::trunc);
        outFile.write(reinterpret_cast<const char*>(image.data()), static_cast<std::streamsize>(image.size()));
        if (!outFile) { logs.push_back("ERROR: No se pudo escribir recomp_rom.z64"); return false; }
    }

    const std::vector<std::string> lookups = addLookupTargets(analyzer, absOutDir / "symbols.toml");
    if (!lookups.empty())
        logs.push_back("Llamadas a codigo no recuperado, resueltas en ejecucion: " + std::to_string(lookups.size() / 2) + " direcciones");
    extendFakeReturns(absOutDir / "symbols.toml", analyzer.getRecompRom());

    {
        const std::string romFile = forwardSlashes(recompRomPath(analyzer, absOutDir));
        const std::string symbolsFile = absOutDirStr + "/symbols.toml";

        std::ofstream outFile((absOutDir / "config.toml").string(), std::ios::trunc);
        if (!outFile.is_open())
        {
            logs.push_back("ERROR: No se pudo escribir config.toml");
            return false;
        }

        outFile << "[input]\n";
        outFile << "has_entrypoint = false\n";
        outFile << "rom_file_path = \"" << romFile << "\"\n";
        outFile << "symbols_file_path = \"" << symbolsFile << "\"\n";
        outFile << "output_func_path = \"" << absOutDirStr << "\"\n";
        outFile << "functions_per_output_file = 50\n";
        outFile << "single_file_output = false\n";
        if (!lookups.empty())
        {
            outFile << "\n[patches]\nstubs = [";
            for (const std::string& name : lookups) outFile << "\"" << name << "\", ";
            outFile << "]\n";
        }
        for (const TomlEntry& e : parseSymbols(absOutDir / "symbols.toml"))
        {
            uint32_t fakeSize = 0;
            outFile << createDirtyPatches(e, analyzer.getRecompRom()) << fakeReturnPatches(e, analyzer.getRecompRom(), fakeSize)
                    << analyzer.tablePatches(e.name);
        }
        outFile.close();
    }

    {
        char modulePath[MAX_PATH] = { 0 };
        GetModuleFileNameA(nullptr, modulePath, MAX_PATH);
        std::filesystem::path appDir = std::filesystem::path(modulePath).parent_path();

        std::vector<std::filesystem::path> candidates = {
            appDir / "N64Recomp.exe",
            appDir / kThirdPartyExe,
            appDir / "../../" / kThirdPartyExe,
            std::filesystem::path(kThirdPartyExe)
        };

        std::filesystem::path exePath;
        for (const auto& candidate : candidates)
        {
            std::error_code candEc;
            if (std::filesystem::exists(candidate, candEc))
            {
                exePath = std::filesystem::weakly_canonical(candidate, candEc);
                break;
            }
        }

        if (exePath.empty())
        {
            logs.push_back("ERROR: No se encontro N64Recomp.exe.");
            return false;
        }

        std::filesystem::path configPath = absOutDir / "config.toml";
        std::string configPathStr = configPath.string();
        std::replace(configPathStr.begin(), configPathStr.end(), '\\', '/');
        std::string commandLine = "\"" + exePath.string() + "\" \"" + configPathStr + "\"";

        std::filesystem::path logFilePath = absOutDir / "n64recomp_stdout.log";
        SECURITY_ATTRIBUTES sa;
        sa.nLength = sizeof(SECURITY_ATTRIBUTES);
        sa.bInheritHandle = TRUE;
        sa.lpSecurityDescriptor = nullptr;

        HANDLE hLogFile = CreateFileA(
            logFilePath.string().c_str(),
            GENERIC_WRITE,
            FILE_SHARE_READ,
            &sa,
            CREATE_ALWAYS,
            FILE_ATTRIBUTE_NORMAL,
            nullptr);

        STARTUPINFOA startupInfo;
        ZeroMemory(&startupInfo, sizeof(startupInfo));
        startupInfo.cb = sizeof(startupInfo);
        startupInfo.dwFlags = STARTF_USESHOWWINDOW | STARTF_USESTDHANDLES;
        startupInfo.wShowWindow = SW_HIDE;
        startupInfo.hStdOutput = hLogFile;
        startupInfo.hStdError = hLogFile;

        PROCESS_INFORMATION processInfo;
        ZeroMemory(&processInfo, sizeof(processInfo));

        if (taskCancelled(task))
        {
            if (hLogFile != INVALID_HANDLE_VALUE) CloseHandle(hLogFile);
            return discardCancelled(absOutDir, logs);
        }
        // N64Recomp va escribiendo funcs_N.c con 50 funciones cada uno: los que ya existen miden su avance
        taskStep(task, "Traduciendo MIPS a C", 0.15f, 0.5f);
        const size_t expectedFiles = parseSymbols(absOutDir / "symbols.toml").size() / 50 + 1;
        ULONGLONG nextCount = 0;
        const auto countOutput = [&]() {
            if (!task || GetTickCount64() < nextCount) return;
            nextCount = GetTickCount64() + 400;
            size_t files = 0;
            std::error_code countEc;
            for (std::filesystem::directory_iterator it(absOutDir, countEc), end; !countEc && it != end; it.increment(countEc))
                files += it->path().extension() == ".c";
            task->advance(static_cast<double>(files) / static_cast<double>(expectedFiles));
        };

        if (!startQuiet(commandLine, nullptr, startupInfo, processInfo))
        {
            logs.push_back("ERROR: No se pudo ejecutar N64Recomp.exe (WinError: " + std::to_string(GetLastError()) + ").");
            if (hLogFile != INVALID_HANDLE_VALUE) CloseHandle(hLogFile);
            return false;
        }

        if (!waitQuiet(processInfo, 300000, task, countOutput) && !taskCancelled(task))
            logs.push_back("ADVERTENCIA: N64Recomp no termino (fallo o mas de 5 minutos); proceso detenido.");

        DWORD exitCode = 0;
        GetExitCodeProcess(processInfo.hProcess, &exitCode);
        CloseHandle(processInfo.hProcess);
        CloseHandle(processInfo.hThread);
        if (hLogFile != INVALID_HANDLE_VALUE) CloseHandle(hLogFile);

        std::ifstream logIn(logFilePath);
        std::string line;
        int shown = 0;
        while (std::getline(logIn, line) && shown < 25)
        {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            if (!line.empty() && line.rfind("[Info] Ambiguous", 0) != 0)
            {
                logs.push_back(line);
                shown++;
            }
        }
        if (exitCode != 0)
            logs.push_back("N64Recomp termino con codigo: " + std::to_string(exitCode));
    }

    if (taskCancelled(task)) return discardCancelled(absOutDir, logs);

    for (const auto& entry : std::filesystem::directory_iterator(absOutDir, ec))
    {
        if (!entry.is_regular_file(ec) || entry.path().extension() != ".c")
            continue;
        if (!entry.path().stem().string().starts_with("funcs_"))
            continue;

        std::ifstream inFile(entry.path(), std::ios::binary);
        if (!inFile.is_open()) continue;

        std::string content((std::istreambuf_iterator<char>(inFile)), std::istreambuf_iterator<char>());
        inFile.close();

        const size_t lastComplete = truncateAtLastCompleteFunction(content);
        if (lastComplete == std::string::npos)
        {
            std::error_code rmEc;
            std::filesystem::remove(entry.path(), rmEc);
            continue;
        }

        if (lastComplete < content.size())
        {
            content.erase(lastComplete);
            std::ofstream outFile(entry.path(), std::ios::binary | std::ios::trunc);
            if (outFile.is_open())
            {
                outFile.write(content.data(), static_cast<std::streamsize>(content.size()));
                outFile.close();
            }
        }
    }

    {
        char modulePath[MAX_PATH] = { 0 };
        GetModuleFileNameA(nullptr, modulePath, MAX_PATH);
        taskStep(task, "Recuperando funciones grandes o cortadas", 0.5f, 0.98f);
        recoverOversizedFunctions(analyzer, absOutDir, std::filesystem::path(modulePath).parent_path(), logs, task);
    }
    if (taskCancelled(task)) return discardCancelled(absOutDir, logs);
    taskStep(task, "Comprobando el resultado", 0.98f, 1.0f);

    int cFileCount = 0;
    for (const auto& entry : std::filesystem::directory_iterator(absOutDir, ec))
    {
        if (entry.is_regular_file(ec) && entry.path().extension() == ".c" && std::filesystem::file_size(entry.path(), ec) > 0)
            cFileCount++;
    }

    if (cFileCount > 0)
    {
        if (stats) *stats = countFunctions(analyzer, absOutDir);
        s_lastOutputDir = absOutDir.string();
        logs.push_back("Archivos C validos listos: " + std::to_string(cFileCount));
        return true;
    }

    logs.push_back("No se genero ningun archivo .c valido.");
    return false;
}

std::string& RecompilerEngine::lastOutputDir()
{
    return s_lastOutputDir;
}


