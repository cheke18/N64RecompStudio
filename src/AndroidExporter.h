#pragma once

#include <filesystem>
#include <string>
#include <vector>

#include "RomAnalyzer.h"

class TaskProgress;

// gradle.bat de la cache de Gradle del usuario (vacio si no hay: se usaria gradlew.bat del proyecto)
std::string findGradleBat();

// assets/game_logos/<gameId>.png buscando desde `startDir` hacia arriba (vacio si no hay)
std::filesystem::path findGameLogoFile(const std::string& startDir, const std::string& gameId);

// Exporta un proyecto Android (Gradle + NDK) a partir de una plantilla y de
// los resultados de la recompilacion (funciones .c, ROM normalizada, etc.).
//
// Devuelve true cuando el proyecto se genera correctamente. Cualquier paso
// fallido se registra en `logs`.
bool exportAndroidProject(
    const std::string& templateDir,
    const std::string& recompOutputDir,
    const std::string& androidOutDir,
    const RomHeader& header,
    std::vector<std::string>& logs,
    TaskProgress* task = nullptr);  // avance (0..1) y cancelacion

// Compila el APK de release del proyecto Android dentro de androidProjectDir
// ejecutando `cmd.exe /c gradlew.bat assembleRelease` con captura de salida.
// Primero escribe keystore.properties con las credenciales de firma. Devuelve
// true solo si el build termina con codigo de salida 0 y el APK existe.
bool buildAndroidApk(
    const std::string& androidProjectDir,
    const std::string& outputApkPath,
    const std::string& keystorePath,
    const std::string& keyAlias,
    const std::string& storePassword,
    const std::string& keyPassword,
    std::vector<std::string>& logs,
    TaskProgress* task = nullptr);  // avance segun las tareas de Gradle y los objetos compilados; al cancelar
                                    // se detienen Gradle y todos sus procesos
