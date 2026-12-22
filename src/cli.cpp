// N64RecompCli: las mismas etapas que el Studio sin ventana, para compilar el catalogo por lotes.
// Analiza una ROM, la recompila a C y exporta su proyecto Android. El APK lo compila quien llama (Gradle).
//
//   N64RecompCli --rom <archivo> --plantilla <templates/android_ndk> --recomp <carpeta> --proyecto <carpeta> [--destino android|quest|windows] [--exe <carpeta>]
//
// Con --destino windows el proyecto es de CMake; con --exe <carpeta> ademas se compila con MSVC y el .exe queda en esa carpeta.
//
// Las carpetas de salida se BORRAN antes de escribir en ellas. La ultima linea, `RESULTADO clave=valor...`,
// resume el resultado; sale con 0 si el proyecto quedo exportado.
#include "AndroidExporter.h"
#include "RecompilerEngine.h"
#include "RomAnalyzer.h"

#include <cstdio>
#include <filesystem>
#include <map>
#include <string>
#include <vector>

namespace {

// Solo las lineas que explican un fallo o resumen una etapa: los logs completos son enormes
void print(const char* stage, const std::vector<std::string>& logs) {
    static const char* const keep[] = { "ERROR", "ADVERTENCIA", "Cobertura", "Stubs generados", "recuperadas", "Bloques comprimidos", "planificador", "Cambio de proceso" };
    for (const std::string& line : logs)
        for (const char* word : keep)
            if (line.find(word) != std::string::npos) { std::printf("[%s] %s\n", stage, line.c_str()); break; }
    std::fflush(stdout);
}

}  // namespace

int main(int argc, char** argv) {
    if (argc == 2 && std::string(argv[1]) == "--gradle") {  // solo el Gradle que usaria el Studio
        std::printf("GRADLE %s\n", findGradleBat().c_str());
        return 0;
    }
    std::map<std::string, std::string> args;
    for (int i = 1; i + 1 < argc; i += 2) args[argv[i]] = argv[i + 1];
    const std::string rom = args["--rom"], templateDir = args["--plantilla"], recomp = args["--recomp"], project = args["--proyecto"];
    if (rom.empty() || templateDir.empty() || recomp.empty() || project.empty()) {
        std::puts("uso: N64RecompCli --rom <archivo> --plantilla <carpeta> --recomp <carpeta> --proyecto <carpeta> [--destino android|quest|windows] [--exe <carpeta>]");
        return 2;
    }
    // Una carpeta de salida equivocada se perderia entera: no se admite la raiz de una unidad ni la de la plantilla
    for (const std::string& out : { recomp, project }) {
        std::error_code ec;
        const std::filesystem::path path = std::filesystem::absolute(out, ec);
        if (path.relative_path().empty() || std::filesystem::equivalent(path, templateDir, ec)) {
            std::printf("ERROR: carpeta de salida no admitida: %s\n", out.c_str());
            return 2;
        }
    }
    std::string gradle = findGradleBat();
    std::printf("GRADLE %s\n", gradle.c_str());

    RomAnalyzer analyzer;
    if (!analyzer.loadRom(rom)) {
        print("analisis", analyzer.getLogs());
        std::puts("RESULTADO ok=0 etapa=analisis");
        return 1;
    }
    const RomHeader header = analyzer.getHeader();
    std::printf("JUEGO id=%s cic=%d titulo=%s\n", header.gameId.c_str(), header.cic, header.title.c_str());
    std::fflush(stdout);

    std::vector<std::string> logs;
    RecompilerEngine::Stats stats;
    const bool recompiled = RecompilerEngine::recompileRom(analyzer, recomp, logs, nullptr, &stats);
    print("recomp", logs);
    if (!recompiled) {
        std::puts("RESULTADO ok=0 etapa=recompilacion");
        return 1;
    }

    ExportCoverage cover;
    std::vector<std::string> exportLogs;
    const ExportTarget target = args["--destino"] == "quest" ? ExportTarget::Quest : args["--destino"] == "windows" ? ExportTarget::Windows : ExportTarget::Android;
    const bool exported = exportAndroidProject(templateDir, recomp, project, header, exportLogs, nullptr, &cover, target);
    print("export", exportLogs);
    if (!exported) {
        std::puts("RESULTADO ok=0 etapa=exportacion");
        return 1;
    }
    if (target == ExportTarget::Windows && !args["--exe"].empty()) {
        std::vector<std::string> buildLogs;
        const bool built = buildWindowsExe(project, args["--exe"], header.gameId, buildLogs);
        for (const std::string& line : buildLogs) std::printf("[exe] %s\n", line.c_str());
        if (!built) {
            std::puts("RESULTADO ok=0 etapa=compilacion");
            return 1;
        }
    }
    std::printf("RESULTADO ok=1 funciones=%zu compiladas=%zu total=%zu c=%zu runtime=%zu interpretadas=%zu hardware=%zu sin_cubrir=%zu\n",
                stats.functions, stats.compiled, cover.total(), cover.translated, cover.runtime, cover.interpreted, cover.hardware,
                cover.empty);
    return 0;
}
