#pragma once

#include <string>
#include <vector>

#include "RomAnalyzer.h"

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
    std::vector<std::string>& logs);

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
    std::vector<std::string>& logs);
