// Comprobacion de las herramientas externas que necesita el programa (SDK, NDK, Gradle, JDK, N64Recomp)
#pragma once

#include <filesystem>
#include <string>
#include <vector>

struct ToolStatus
{
    std::string name;    // nombre corto de la herramienta
    bool ok = false;
    std::string detail;  // ruta encontrada o lo que falta
    std::string help;    // como arreglarlo (vacio si esta bien)
};

// `appDir` es la carpeta del ejecutable: las rutas del SDK se leen de templates/android_ndk, las mismas que usaran
// los proyectos exportados. Recorre carpetas: conviene llamarla desde un hilo secundario
// `quest`: ademas comprueba third_party/openxr (el destino Meta Quest)
std::vector<ToolStatus> checkToolchain(const std::filesystem::path& appDir, bool quest = false);
