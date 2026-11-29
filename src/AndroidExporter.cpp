#include <cstdlib>
#include <unordered_set>
#define NOMINMAX
#include "AndroidExporter.h"

#include <windows.h>
#include <fstream>
#include <sstream>
#include <filesystem>
#include <algorithm>
#include <cctype>
#include <string>
#include <regex>
#include <vector>

namespace
{
    static bool isExcludedDir(const std::string& name)
    {
        return name == ".gradle" || name == "build" || name == ".cxx";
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

    // Nombre de la funcion del runtime que sustituye a `fname` (func_XXXXXXXX / static_N_XXXXXXXX), o nullptr
    const char* hardwareHookFor(const std::string& fname, const std::vector<RomSection>& sections, const std::vector<uint8_t>& rom)
    {
        if (fname.size() < 13) return nullptr;
        const uint32_t vram = static_cast<uint32_t>(std::strtoul(fname.c_str() + fname.size() - 8, nullptr, 16));
        size_t start = 0;
        for (const RomSection& s : sections)
            if (vram >= s.vram && vram - s.vram < s.size) { start = static_cast<size_t>(s.rom) + (vram - s.vram); break; }
        if (start == 0) return nullptr;

        bool writes = false, probes = false, pageMask = false, stackArg = false, loops = false, indexFromA0 = false, dacRate = false;
        uint32_t aiRegisters = 0;  // registros que contienen la base de la interfaz de audio (0xA4500000)
        for (size_t off = start; off + 4 <= rom.size() && off < start + 128 * 4; off += 4)
        {
            const uint32_t insn = (static_cast<uint32_t>(rom[off]) << 24) | (static_cast<uint32_t>(rom[off + 1]) << 16) |
                                  (static_cast<uint32_t>(rom[off + 2]) << 8) | static_cast<uint32_t>(rom[off + 3]);
            const uint32_t op = insn >> 26, rt = (insn >> 16) & 0x1Fu;
            if (insn == 0x42000002u) writes = true;                                      // tlbwi
            else if (insn == 0x42000008u) probes = true;                                 // tlbp
            else if ((insn & 0xFFE007FFu) == 0x40800000u)                                // mtc0
            {
                const uint32_t reg = (insn >> 11) & 0x1Fu;
                if (reg == 5) pageMask = true;
                if (reg == 0 && rt == 4) indexFromA0 = true;
            }
            else if (op == 0x23 && ((insn >> 21) & 0x1Fu) == 29 && (insn & 0xFFFFu) == 0x10) stackArg = true;
            else if (op == 0x0F && (insn & 0xFFFFu) == 0xA450u) aiRegisters |= 1u << rt;   // lui reg, 0xA450
            else if (op == 0x2B && (aiRegisters & (1u << ((insn >> 21) & 0x1Fu))) && (insn & 0xFFFFu) == 0x10) dacRate = true;
            else if ((op == 0x05 || op == 0x15) && (insn & 0x8000u)) loops = true;     // bne / bnel hacia atras
            if (insn == 0x03E00008u) break;
        }
        if (dacRate) return "n64_os_ai_set_frequency";
        if (probes) return "n64_os_probe_tlb";
        if (!writes) return nullptr;
        if (pageMask && stackArg) return "n64_os_map_tlb";
        if (loops) return "n64_os_unmap_tlb_all";
        if (indexFromA0 && !pageMask) return "n64_os_unmap_tlb";
        return nullptr;  // p. ej. osMapTLBRdb: solo depuracion
    }

    // Reconoce por su codigo (libultra compilada con IDO) las dos funciones que registran colas de eventos
    const char* libultraEventHook(const std::string& body)
    {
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

        std::string safeLabel = title;
        std::replace(safeLabel.begin(), safeLabel.end(), '"', '\'');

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
        const char* userProfile = std::getenv("USERPROFILE");
        if (!userProfile)
            return "";

        std::error_code ec;
        std::filesystem::path distsDir = std::filesystem::path(userProfile) / ".gradle" / "wrapper" / "dists";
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
}
bool exportAndroidProject(
const std::string& templateDir,
const std::string& recompOutputDir,
const std::string& androidOutDir,
const RomHeader& header,
std::vector<std::string>& logs)
{
logs.clear();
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
std::filesystem::remove_all(androidOutDir, ec);
if (ec)
{
logs.push_back("ERROR: No se pudo eliminar el directorio de salida previo: " + androidOutDir);
return false;
}
if (!copyDirectoryRecursive(templateDir, androidOutDir, logs))
return false;
logs.push_back("Copiando plantilla a: " + androidOutDir);
int copiedCount = 0;
    {
        std::filesystem::path recompDir = std::filesystem::path(androidOutDir) / "app" / "src" / "main" / "cpp" / "recomp";
std::filesystem::create_directories(recompDir, ec);
if (ec)
{
logs.push_back("ERROR: No se pudo crear el directorio recomp: " + recompDir.string());
return false;
}
for (const auto& entry : std::filesystem::directory_iterator(recompOutputDir, ec))
{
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
                while (std::getline(inC, lineC))
                {
                                        size_t fnTag = lineC.find("void func_");
                    if (fnTag != std::string::npos && lineC.find("(uint8_t* rdram, recomp_context* ctx) {") != std::string::npos && fnTag + 18 <= lineC.size())
                    {
                        std::string hexAddr = lineC.substr(fnTag + 10, 8);
                        lineC += " n64_trace_func(0x" + hexAddr + "u);";
                    }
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
                                size_t comma = args.find(',');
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
                    patchedLines.push_back(std::move(lineC));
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
                    std::string body = fullC.substr(bodyStart, bodyEnd - bodyStart);

                    // Mando (libultra): se sustituyen por la lectura tactil de main.cpp
                    {
                        struct ContHook { const char* name; std::vector<const char*> needles; };
                        static const std::vector<ContHook> contHooks = {
                            { "n64_os_cont_init", { "addiu       $sp, $sp, -0x80", "0xA120", "sw          $a2, 0x88($sp)" } },
                            { "n64_os_cont_start_read_data", { "addiu       $sp, $sp, -0x20", "slti        $at, $t1, 0x10", "addiu       $t7, $zero, 0xFF", "addiu       $t2, $zero, 0x1\n" } },
                            { "n64_os_cont_get_read_data", { "lwl         $at, 0x0($t9)", "andi        $t3, $t2, 0xC0", "addiu       $a0, $a0, 0x6\n", "lbu         $t7, 0x" } },
                        };
                        for (const ContHook& ch : contHooks)
                        {
                            bool match = body.find(ch.name) == std::string::npos;
                            for (const char* needle : ch.needles) match = match && body.find(needle) != std::string::npos;
                            if (!match) continue;
                            std::string hook = std::string("\n    ") + ch.name + "(rdram, ctx); return;";
                            fullC.insert(bodyStart + 1, hook);
                            bodyEnd += hook.size();
                            modifiedOs = true;
                        }
                    }
                    // Firma de osCreateThread: guarda a0..a3 en 0x20..0x2C($sp) y lee 0x30($sp)
                    if (body.find("sw          $a0, 0x28($sp)") != std::string::npos &&
                        body.find("sw          $a2, 0x30($sp)") != std::string::npos &&
                        body.find("(0X14)), (ctx->r14))") != std::string::npos &&
                        // SR inicial del hilo (0xFF03): descarta funciones del juego con el mismo marco de pila
                        body.find("$zero, 0xFF03") != std::string::npos &&
                        body.find("n64_on_os_create_thread") == std::string::npos)
                    {
                        std::string hook = "\n    n64_on_os_create_thread(rdram, (uint32_t)ctx->r4, (uint32_t)ctx->r5, (uint32_t)ctx->r6, (uint32_t)ctx->r7, (uint32_t)n64_mem_read32(rdram, (uint64_t)(ctx->r29 + 0x10)));";
                        fullC.insert(bodyStart + 1, hook);
                        bodyEnd += hook.size();
                        modifiedOs = true;
                    }
                    // Firma universal de osPiStartDma: stack -0x28, guarda a0..a3 en 0x28..0x34($sp) y sin break 7
                    else if (body.find("addiu       $sp, $sp, -0x28") != std::string::npos &&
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
                    // Firma universal de osRecvMesg: stack -0x28, guarda a0..a2 en 0x28..0x30($sp) y tiene break 7
                    else if (body.find("addiu       $sp, $sp, -0x28") != std::string::npos &&
                             body.find("sw          $a0, 0x28($sp)") != std::string::npos &&
                             body.find("sw          $a2, 0x30($sp)") != std::string::npos &&
                             body.find("break       7") != std::string::npos &&
                             // osRecvMesg no compara validCount con msgCount (slt); osJamMesg/osSendMesg si
                             body.find("slt         $at") == std::string::npos &&
                             body.find("n64_os_recv_mesg") == std::string::npos)
                    {
                        std::string hook = "\n    n64_os_recv_mesg(rdram, ctx); return;";
                        fullC.insert(bodyStart + 1, hook);
                        bodyEnd += hook.size();
                        modifiedOs = true;
                    }
                    // Firma universal de osSendMesg: stack -0x38, guarda a0..a2 en 0x38..0x40($sp) y tiene break 7
                    else if (body.find("addiu       $sp, $sp, -0x38") != std::string::npos &&
                             body.find("sw          $a0, 0x38($sp)") != std::string::npos &&
                             body.find("sw          $a2, 0x40($sp)") != std::string::npos &&
                             body.find("break       7") != std::string::npos &&
                             body.find("n64_os_send_mesg") == std::string::npos)
                    {
                        std::string hook = "\n    n64_os_send_mesg(rdram, ctx); return;";
                        fullC.insert(bodyStart + 1, hook);
                        bodyEnd += hook.size();
                        modifiedOs = true;
                    }
                    // Firma universal de osSpTaskLoad: escribe en SP_MEM_ADDR_REG (0x04040000) y lee 0x10($a0)
                    else if (body.find("0x404") != std::string::npos &&
                             body.find("0x10($a0)") != std::string::npos &&
                             body.find("n64_os_sp_task_load") == std::string::npos)
                    {
                        std::string hook = "\n    n64_os_sp_task_load(rdram, ctx); return;";
                        fullC.insert(bodyStart + 1, hook);
                        bodyEnd += hook.size();
                        modifiedOs = true;
                    }
                    // Firma universal de osSpTaskStartGo: escribe en SP_STATUS_REG (0x04040010)
                    else if ((body.find("0x404") != std::string::npos || body.find("0X404") != std::string::npos) &&
                             body.find("0x10($") != std::string::npos &&
                             body.size() < 1200 &&
                             body.find("n64_os_sp_task_start_go") == std::string::npos)
                    {
                        std::string hook = "\n    n64_os_sp_task_start_go(rdram, ctx); return;";
                        fullC.insert(bodyStart + 1, hook);
                        bodyEnd += hook.size();
                        modifiedOs = true;
                    }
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
                if (modifiedOs)
                {
                    std::ofstream outOs(targetPath, std::ios::trunc);
                    outOs << fullC;
                }
            }
}
}
}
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
        std::ifstream romIn(std::filesystem::path(recompOutputDir) / "normalized.z64", std::ios::binary);
        const std::vector<uint8_t> romBytes((std::istreambuf_iterator<char>(romIn)), std::istreambuf_iterator<char>());
        // Cuerpo de un stub: vacio (devuelve 0), salvo las funciones de hardware reconocidas
        auto stubBody = [&](const std::string& fname) -> std::string {
            if (const char* hook = hardwareHookFor(fname, romSections, romBytes))
            {
                logs.push_back("Hardware HLE: " + fname + " -> " + hook);
                return std::string("{ ") + hook + "(rdram, ctx); }";
            }
            return "{ (void)rdram; ctx->r2 = 0; }";
        };

        std::ofstream stubsOut(recompDir / "missing_stubs.c", std::ios::trunc);
        if (stubsOut.is_open())
        {
            stubsOut << "#include \"recomp.h\"\n#include \"funcs.h\"\n\n";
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
                                continue;
                            }
                        }
                        stubsOut << "void " << fname << "(uint8_t* rdram, recomp_context* ctx) " << stubBody(fname) << "\n";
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
                                continue;
                            }
                        }
                        stubsOut << "void " << fname << "(uint8_t* rdram, recomp_context* ctx) " << stubBody(fname) << "\n";
                        stubCount++;
                    }
                }
            }

            logs.push_back("Stubs generados para funciones omitidas: " + std::to_string(stubCount));
    // Generar tabla de despacho de funciones por VRAM (func_table.c)
    {
        std::vector<std::pair<uint32_t, std::string>> entries;
        for (const auto& fn : definedFuncs)
        {
            if (fn.rfind("func_", 0) == 0 && fn.size() >= 13)
            {
                std::string hexPart = fn.substr(5, 8);
                char* endp = nullptr;
                uint32_t addr = static_cast<uint32_t>(std::strtoul(hexPart.c_str(), &endp, 16));
                if (endp && *endp == '\0' && addr >= 0x80000000u)
                {
                    entries.emplace_back(addr, fn);
                }
            }
        }
        std::sort(entries.begin(), entries.end(), [](const auto& a, const auto& b) { return a.first < b.first; });

        std::ofstream tblOut(recompDir / "func_table.c", std::ios::trunc);
        if (tblOut.is_open())
        {
            tblOut << "#include <stddef.h>\n#include <stdint.h>\n#include \"recomp.h\"\n#include \"funcs.h\"\n\n";
            for (const auto& kv : entries)
            {
                tblOut << "extern void " << kv.second << "(uint8_t* rdram, recomp_context* ctx);\n";
            }
            tblOut << "\ntypedef struct { uint32_t vram; recomp_func_t* fn; } FuncEntry;\n";
            tblOut << "static const FuncEntry kFuncTable[] = {\n";
            for (const auto& kv : entries)
            {
                tblOut << "    { 0x" << std::hex << kv.first << "u, " << kv.second << " },\n";
            }
            tblOut << "};\n\n";
            tblOut << "static void missing_lookup(uint8_t* r, recomp_context* c) { (void)r; (void)c; }\nrecomp_func_t* get_function(int32_t vram) {\n";
            tblOut << "    uint32_t target = (uint32_t)vram;\n";
            tblOut << "    size_t lo = 0, hi = sizeof(kFuncTable) / sizeof(kFuncTable[0]);\n";
            tblOut << "    while (lo < hi) {\n";
            tblOut << "        size_t mid = lo + (hi - lo) / 2;\n";
            tblOut << "        if (kFuncTable[mid].vram == target) return kFuncTable[mid].fn;\n";
            tblOut << "        if (kFuncTable[mid].vram < target) lo = mid + 1;\n";
            tblOut << "        else hi = mid;\n";
            tblOut << "    }\n";
            tblOut << "    void missing_lookup(uint8_t* r, recomp_context* c); return missing_lookup;\n";
            tblOut << "}\n";
            logs.push_back("Tabla de funciones VRAM generada: " + std::to_string(entries.size()) + " entradas.");
        }
    }
        }
    }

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
if (!updateGradleFiles(androidOutDir, safeGameId, logs))
return false;
logs.push_back("Actualizando settings.gradle y app/build.gradle");
if (!updateManifestLabel(androidOutDir, cleanTitle, logs))
return false;
logs.push_back("Actualizando AndroidManifest.xml");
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
std::vector<std::string>& logs)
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
std::string cmdLine = "cmd.exe /c " + gradleExe + " " + gradleTask + " --no-daemon";
PROCESS_INFORMATION processInfo;
ZeroMemory(&processInfo, sizeof(processInfo));
if (!CreateProcessA(nullptr, cmdLine.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr,
androidProjectDir.c_str(), &startupInfo, &processInfo))
{
logs.push_back("ERROR: No se pudo lanzar Gradle (WinError: " + std::to_string(GetLastError()) + ").");
CloseHandle(hWrite);
CloseHandle(hRead);
return false;
}
CloseHandle(hWrite);
std::string pending;
char buffer[4096];
DWORD bytesRead = 0;
while (ReadFile(hRead, buffer, sizeof(buffer) - 1, &bytesRead, nullptr) && bytesRead > 0)
{
buffer[bytesRead] = '\0';
pending += buffer;
size_t pos = 0;
while ((pos = pending.find('\n')) != std::string::npos)
{
std::string line = pending.substr(0, pos);
if (!line.empty() && line.back() == '\r')
line.pop_back();
if (!line.empty())
logs.push_back(line);
pending.erase(0, pos + 1);
}
}
if (!pending.empty())
logs.push_back(pending);
CloseHandle(hRead);
WaitForSingleObject(processInfo.hProcess, INFINITE);
DWORD exitCode = 0;
GetExitCodeProcess(processInfo.hProcess, &exitCode);
CloseHandle(processInfo.hProcess);
CloseHandle(processInfo.hThread);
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




























