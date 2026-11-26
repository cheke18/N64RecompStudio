#include "RecompilerEngine.h"
#include "RomAnalyzer.h"

#include <windows.h>
#include <fstream>
#include <sstream>
#include <filesystem>
#include <algorithm>
#include <vector>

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
}

std::string RecompilerEngine::s_lastOutputDir{};

bool RecompilerEngine::recompileRom(
    const RomAnalyzer& analyzer,
    const std::string& outputDir,
    std::vector<std::string>& logs)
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

    if (!analyzer.exportToml((absOutDir / "symbols.toml").string()))
    {
        logs.push_back("ERROR: No se pudo exportar symbols.toml");
        return false;
    }

    {
        const std::string romFile = absOutDirStr + "/normalized.z64";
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

        if (!CreateProcessA(
                nullptr,
                commandLine.data(),
                nullptr, nullptr, TRUE,
                CREATE_NO_WINDOW, nullptr, nullptr,
                &startupInfo, &processInfo))
        {
            logs.push_back("ERROR: No se pudo ejecutar N64Recomp.exe (WinError: " + std::to_string(GetLastError()) + ").");
            if (hLogFile != INVALID_HANDLE_VALUE) CloseHandle(hLogFile);
            return false;
        }

        DWORD waitRes = WaitForSingleObject(processInfo.hProcess, 300000);
        if (waitRes == WAIT_TIMEOUT)
        {
            logs.push_back("ADVERTENCIA: N64Recomp excedio 60s, deteniendo proceso.");
            TerminateProcess(processInfo.hProcess, 1);
            WaitForSingleObject(processInfo.hProcess, 2000);
        }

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
            if (!line.empty())
            {
                logs.push_back(line);
                shown++;
            }
        }
        if (exitCode != 0)
            logs.push_back("N64Recomp termino con codigo: " + std::to_string(exitCode));
    }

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

    int cFileCount = 0;
    for (const auto& entry : std::filesystem::directory_iterator(absOutDir, ec))
    {
        if (entry.is_regular_file(ec) && entry.path().extension() == ".c" && std::filesystem::file_size(entry.path(), ec) > 0)
            cFileCount++;
    }

    if (cFileCount > 0)
    {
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


