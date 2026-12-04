#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

class TaskProgress;

// Parches de ROM (IPS, BPS y xdelta / VCDIFF) y lectura de la carpeta de mods que organiza Mod&TextFinder:
// mods/<GAMEID>/<Tipo>/<mod>/mod.txt

// Aplica `patch` a `source` (una ROM en orden big endian, .z64). Si el parche se hizo contra la ROM en otro orden
// de bytes (.v64 / .n64) y su formato permite comprobarlo, se convierte, se parchea y se devuelve en big endian.
// `notes` recibe avisos para el registro. Devuelve false con el motivo en `error`; `target` queda sin usar
bool applyRomPatch(const std::vector<uint8_t>& source, const std::vector<uint8_t>& patch, std::vector<uint8_t>& target,
                   std::string& notes, std::string& error);

// Un parche concreto de un mod de la carpeta
struct ModPatch {
    std::string type;      // "Traducciones" o "Hacks"
    std::string mod;       // carpeta del mod (UTF-8)
    std::string file;      // ruta del parche dentro del mod (UTF-8), como en mod.txt
    std::string language;  // idioma declarado, si lo hay
    std::filesystem::path path;
    // Los rellena checkModPatches
    std::string problem;             // no se puede aplicar a la ROM cargada: motivo
    std::string warning;             // se aplica, pero su nombre apunta a otra region o revision
    std::vector<std::string> twins;  // otros archivos del mod que dan exactamente la misma ROM (no se listan aparte)
};

// Carpeta `mods` junto a `start` o en una carpeta superior (vacia si no hay)
std::filesystem::path findModsRoot(const std::filesystem::path& start);

// Una entrada de mods/<gameId>/Traducciones, /Hacks o /Trucos, para mostrarla
struct ModEntry {
    std::string type;      // "Traducciones", "Hacks" o "Trucos"
    std::string name;      // carpeta o archivo (UTF-8)
    std::string language;  // idioma declarado en mod.txt, si lo hay
    std::vector<std::string> cheats;  // Trucos: nombres que ofrecera el menu del APK
    int unsupportedCheats = 0;        // Trucos con codigos que el APK no admite
};

// `crc1` y `crc2` de la ROM: los archivos con codigos de varios juegos solo aportan los suyos
std::vector<ModEntry> scanModEntries(const std::filesystem::path& modsRoot, const std::string& gameId,
                                     uint32_t crc1, uint32_t crc2);

// Parches de mods/<gameId>/Traducciones y /Hacks, segun la linea `parches=` de cada mod.txt
std::vector<ModPatch> scanModPatches(const std::filesystem::path& modsRoot, const std::string& gameId);

// Prueba cada parche con la ROM cargada (`rom` en big endian) y limpia la lista: anota los que no sirven, deja uno
// solo de los que, dentro de un mod, producen la misma ROM (antes .bps, despues .xdelta y por ultimo .ips) y avisa
// en los .ips de otra region o revision, porque ese formato no lo comprueba. `task`: avance (0..1) y cancelacion
void checkModPatches(std::vector<ModPatch>& patches, const std::vector<uint8_t>& rom, TaskProgress* task = nullptr);
