#pragma once

#include <string>
#include <vector>

class RomAnalyzer;

// RecompilerEngine wraps the bundled N64Recomp tool. It prepares an output
// directory (normalised ROM + symbols.toml + config.toml) and then launches
// the external compiler, forwarding every line of its output to a log vector.
class RecompilerEngine
{
public:
    // Result struct returned by the UI button helper. Kept here so main.cpp
    // can use RecompilerEngine::RunResult without an extra include.
    struct RunResult
    {
        std::string outputDir;
        std::vector<std::string> logs;
        bool ok = false;
        std::string error;
    };

    // Creates outputDir, writes normalized.z64 from analyzer.getRomData(),
    // exports symbols.toml via analyzer.exportToml(), writes config.toml and
    // finally runs third_party/N64Recomp/build/Release/N64Recomp.exe passing
    // the config.toml path. Returns true if any .c file exists in outputDir.
    static bool recompileRom(
        const RomAnalyzer& analyzer,
        const std::string& outputDir,
        std::vector<std::string>& logs);

    // Directorio de salida de la ultima recompilacion exitosa. Es un miembro
    // static porque representa una caché de proceso compartida por la UI.
    static std::string& lastOutputDir();

private:
    static std::string s_lastOutputDir;
};
