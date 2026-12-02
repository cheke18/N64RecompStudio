#define NOMINMAX
#include "ToolchainCheck.h"
#include "AndroidExporter.h"

#include <windows.h>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <regex>

namespace
{
    namespace fs = std::filesystem;

    // Versiones que usa el plugin de Android de la plantilla cuando app/build.gradle no pide otras
    constexpr const char* kDefaultNdk = "25.1.8937393";
    constexpr const char* kDefaultCmake = "3.22.1";

    std::string readText(const fs::path& file)
    {
        std::ifstream in(file, std::ios::binary);
        return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    }

    std::string firstMatch(const std::string& text, const char* pattern, const std::string& fallback = {})
    {
        std::smatch m;
        return std::regex_search(text, m, std::regex(pattern)) ? m[1].str() : fallback;
    }

    bool isFile(const fs::path& p) { std::error_code ec; return fs::is_regular_file(p, ec); }
    bool isFolder(const fs::path& p) { std::error_code ec; return fs::is_directory(p, ec); }

    bool hasEntries(const fs::path& folder)
    {
        std::error_code ec;
        fs::directory_iterator it(folder, ec);
        return !ec && it != fs::directory_iterator();
    }

    // sdk.dir de local.properties (con \\ y \: como las escribe Android Studio); si no esta, las variables de entorno
    std::string sdkPath(const fs::path& templateDir)
    {
        std::string value = firstMatch(readText(templateDir / "local.properties"), "(?:^|\\n)\\s*sdk\\.dir\\s*=\\s*([^\\r\\n]+)");
        if (value.empty())
        {
            for (const char* name : { "ANDROID_HOME", "ANDROID_SDK_ROOT" })
                if (const char* env = std::getenv(name)) return env;
            return {};
        }
        std::string plain;
        for (size_t i = 0; i < value.size(); ++i)
        {
            if (value[i] == '\\' && i + 1 < value.size()) ++i;
            plain += value[i];
        }
        while (!plain.empty() && plain.back() == ' ') plain.pop_back();
        return plain;
    }

    std::string installedVersions(const fs::path& folder)
    {
        std::string list;
        std::error_code ec;
        for (const auto& entry : fs::directory_iterator(folder, ec))
            if (entry.is_directory(ec)) list += (list.empty() ? "" : ", ") + entry.path().filename().string();
        return list;
    }
}

std::vector<ToolStatus> checkToolchain(const fs::path& appDir, ToolTarget target)
{
    std::vector<ToolStatus> result;
    const fs::path templateDir = appDir / "templates" / "android_ndk";
    const bool hasTemplate = isFile(templateDir / "app" / "build.gradle");
    result.push_back({ "Plantilla Android", hasTemplate, templateDir.string(),
                       hasTemplate ? "" : "Vuelve a compilar N64RecompStudio: la carpeta templates se copia junto al programa." });

    if (target == ToolTarget::Windows)
    {
        // Sin Android: el motor es el mismo y solo hacen falta CMake y las herramientas de C++ de Visual Studio
        const fs::path windowsTemplate = appDir / "templates" / "windows";
        const bool hasWindows = isFile(windowsTemplate / "CMakeLists.txt") && isFile(windowsTemplate / "win_platform.cpp");
        result.push_back({ "Plantilla Windows", hasWindows, windowsTemplate.string(),
                           hasWindows ? "" : "Vuelve a compilar N64RecompStudio: la carpeta templates se copia junto al programa." });
        const std::string cmake = findCmakeExe();
        result.push_back({ "CMake", !cmake.empty(), cmake.empty() ? std::string("No se encuentra cmake.exe") : cmake,
                           cmake.empty() ? "Instala CMake (cmake.org) y añádelo al PATH." : "" });
        const std::string vs = findVisualStudioCpp();
        result.push_back({ "Visual Studio (MSVC)", !vs.empty(), vs.empty() ? std::string("No se encuentra Visual Studio con C++") : vs,
                           vs.empty() ? "Instala Visual Studio (o Build Tools) con la carga de trabajo «Desarrollo para el escritorio con C++»." : "" });
        const char* const relative = "third_party/N64Recomp/build/Release/N64Recomp.exe";
        ToolStatus recomp{ "N64Recomp", false, "No se encuentra N64Recomp.exe", "Compila third_party/N64Recomp en modo Release." };
        for (const fs::path& candidate : { appDir / "N64Recomp.exe", appDir / relative, appDir / "../../" / relative, fs::path(relative) })
        {
            if (!isFile(candidate)) continue;
            std::error_code ec;
            recomp = { "N64Recomp", true, fs::weakly_canonical(candidate, ec).string(), "" };
            break;
        }
        result.push_back(recomp);
        return result;
    }

    const std::string gradleFile = readText(templateDir / "app" / "build.gradle");
    const std::string platform = firstMatch(gradleFile, "compileSdk(?:Version)?\\s*=?\\s*(\\d+)", "34");
    const std::string ndkVersion = firstMatch(gradleFile, "ndkVersion\\s*=?\\s*[\"']([^\"']+)", kDefaultNdk);

    const std::string sdkText = sdkPath(templateDir);
    const fs::path sdk = sdkText;
    {
        ToolStatus status{ "Android SDK", false, sdkText, "" };
        if (sdkText.empty() || !isFolder(sdk))
        {
            status.detail = sdkText.empty() ? "No hay ninguna ruta configurada" : "No existe la carpeta " + sdkText;
            status.help = "Instala Android Studio y escribe la ruta del SDK en templates/android_ndk/local.properties (sdk.dir=...).";
        }
        else if (!isFolder(sdk / "platforms" / ("android-" + platform)))
        {
            status.detail = "Falta la plataforma android-" + platform + " en " + sdkText;
            status.help = "Android Studio > SDK Manager > SDK Platforms: instala Android API " + platform + ".";
        }
        else if (!hasEntries(sdk / "build-tools"))
        {
            status.detail = "Faltan las Build-Tools en " + sdkText;
            status.help = "Android Studio > SDK Manager > SDK Tools: instala Android SDK Build-Tools.";
        }
        else status.ok = true;
        result.push_back(status);
    }
    {
        ToolStatus status{ "Android NDK", false, "", "" };
        const fs::path ndk = sdk / "ndk" / ndkVersion;
        if (!sdkText.empty() && isFile(ndk / "source.properties"))
        {
            status.ok = true;
            status.detail = ndkVersion + " en " + ndk.string();
        }
        else
        {
            const std::string others = installedVersions(sdk / "ndk");
            status.detail = "Falta la versión " + ndkVersion + (others.empty() ? "" : " (instaladas: " + others + ")");
            status.help = "Android Studio > SDK Manager > SDK Tools > Show Package Details > NDK: instala " + ndkVersion + ".";
        }
        result.push_back(status);
    }
    {
        const fs::path cmake = sdk / "cmake" / kDefaultCmake / "bin";
        const bool ok = !sdkText.empty() && isFile(cmake / "cmake.exe") && isFile(cmake / "ninja.exe");
        result.push_back({ "CMake del SDK", ok, ok ? cmake.string() : std::string("Falta la versión ") + kDefaultCmake,
                           ok ? "" : std::string("Android Studio > SDK Manager > SDK Tools > CMake: instala ") + kDefaultCmake + "." });
    }
    {
        ToolStatus status{ "Gradle", false, findGradleBat(), "" };
        if (!status.detail.empty()) status.ok = true;
        else if (isFile(templateDir / "gradlew.bat") && isFile(templateDir / "gradle" / "wrapper" / "gradle-wrapper.jar"))
        {
            status.ok = true;
            status.detail = "Se usara gradlew.bat (la primera compilacion lo descarga)";
        }
        else
        {
            status.detail = "No hay gradle.bat en la cache ni gradlew.bat en la plantilla";
            status.help = "Abre cualquier proyecto en Android Studio una vez para que descargue Gradle.";
        }
        result.push_back(status);
    }
    {
        ToolStatus status{ "Java (JDK)", false, "", "" };
        const char* home = std::getenv("JAVA_HOME");
        char found[MAX_PATH] = {};
        if (home && *home)
        {
            status.ok = isFile(fs::path(home) / "bin" / "java.exe");
            status.detail = status.ok ? std::string(home) : "JAVA_HOME apunta a una carpeta sin Java: " + std::string(home);
        }
        else if (SearchPathA(nullptr, "java.exe", nullptr, MAX_PATH, found, nullptr))
        {
            status.ok = true;
            status.detail = found;
        }
        else status.detail = "No se encuentra java.exe";
        if (!status.ok) status.help = "Instala un JDK 17 y define la variable de entorno JAVA_HOME.";
        result.push_back(status);
    }
    {
        const char* const relative = "third_party/N64Recomp/build/Release/N64Recomp.exe";
        ToolStatus status{ "N64Recomp", false, "No se encuentra N64Recomp.exe", "Compila third_party/N64Recomp en modo Release." };
        for (const fs::path& candidate : { appDir / "N64Recomp.exe", appDir / relative, appDir / "../../" / relative, fs::path(relative) })
        {
            if (!isFile(candidate)) continue;
            std::error_code ec;
            status = { "N64Recomp", true, fs::weakly_canonical(candidate, ec).string(), "" };
            break;
        }
        result.push_back(status);
    }
    if (target == ToolTarget::Quest)
    {
        const fs::path openxr = findOpenXrDir(appDir.string());
        result.push_back({ "OpenXR (Quest)", !openxr.empty(), openxr.empty() ? "No se encuentra third_party/openxr" : openxr.string(),
                           openxr.empty() ? "Ejecuta python scripts/preparar_openxr.py (descarga el cargador oficial de Khronos, unos 4 MB)." : "" });
    }
    return result;
}
