#pragma once

#include <filesystem>
#include <string>
#include <vector>

#include "RomAnalyzer.h"

class TaskProgress;

// Como queda cubierta en el APK cada funcion que el juego puede llamar
struct ExportCoverage {
    size_t translated = 0;   // recompiladas a C
    size_t runtime = 0;      // sustituidas por una funcion del runtime
    size_t interpreted = 0;  // sin traducir: las ejecuta el interprete
    size_t hardware = 0;     // cache, coprocesador del sistema o perifericos: sin efecto en Android
    size_t empty = 0;        // sin cubrir
    size_t total() const { return translated + runtime + interpreted + hardware + empty; }
};

// gradle.bat de la cache de Gradle del usuario (vacio si no hay: se usaria gradlew.bat del proyecto)
std::string findGradleBat();

// assets/game_logos/<gameId>.png buscando desde `startDir` hacia arriba (vacio si no hay)
std::filesystem::path findGameLogoFile(const std::string& startDir, const std::string& gameId);

// Para quien se exporta: un telefono / tablet o un visor Meta Quest 2 / 3 (OpenXR). El segundo usa el mismo motor y
// superpone templates/quest_openxr a la plantilla de Android
// Windows (.exe): el mismo motor con una capa de plataforma de Win32 + WGL + WASAPI + XInput (templates/windows)
enum class ExportTarget { Android, Quest, Windows };

// third_party/openxr (cabeceras y cargador de Khronos, ver scripts/preparar_openxr.py) buscando desde `startDir`
// hacia arriba; vacio si falta algo
std::filesystem::path findOpenXrDir(const std::string& startDir);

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
    TaskProgress* task = nullptr,   // avance (0..1) y cancelacion
    ExportCoverage* coverage = nullptr,
    ExportTarget target = ExportTarget::Android);

// Windows (.exe). exportAndroidProject con destino Windows deja un proyecto CMake en `projectDir` (src/, assets/,
// CMakeLists.txt, game.ico y game.rc); esta funcion lo compila con MSVC (Release) y deja el .exe con sus recursos
// (carpeta assets) en `outDir`. Devuelve true solo si el .exe existe. Se puede cancelar con `task`.
bool buildWindowsExe(
    const std::string& projectDir,
    const std::string& outDir,
    const std::string& gameId,
    std::vector<std::string>& logs,
    TaskProgress* task = nullptr);

// cmake.exe (PATH, o Archivos de programa) y el Visual Studio con las herramientas de C++ (vacio si faltan)
void setSelectedHdTextures(const std::vector<std::string>& packs);
std::string findCmakeExe();
std::string findVisualStudioCpp();

// ADB: dispositivos conectados e instalacion directa del APK. `state` es lo que informa adb: device (listo),
// unauthorized (hay que aceptar la depuracion USB en el dispositivo), offline...
struct AdbDevice
{
    std::string serial, state, model;  // model sin guiones bajos: "SM X520", "Quest 2"
    bool ready() const { return state == "device"; }
    bool unauthorized() const { return state == "unauthorized"; }
};

// adb.exe del SDK de Android que usan las plantillas (platform-tools), ANDROID_HOME o el PATH; vacio si no hay
std::string findAdbExe(const std::string& appDir);
// `adb devices -l`; false (con `error`) si adb falta o no responde
bool listAdbDevices(const std::string& adb, std::vector<AdbDevice>& devices, std::string& error);
// com.n64recomp.<id> (+ .quest en el destino Quest): el paquete que genera el exportador
std::string androidPackageName(const std::string& gameId, ExportTarget target);
// adb -s <serial> install -r <apk>; cancelable
bool adbInstallApk(const std::string& adb, const std::string& serial, const std::string& apk, std::vector<std::string>& logs, TaskProgress* task = nullptr);
// adb shell monkey -p <paquete> -c android.intent.category.LAUNCHER 1
bool adbLaunchApp(const std::string& adb, const std::string& serial, const std::string& package, std::vector<std::string>& logs);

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
