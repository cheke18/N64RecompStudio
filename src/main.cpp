#define NOMINMAX
#include <windows.h>
#include <commdlg.h>
#include <shellapi.h>
#include <d3d11.h>

#include <string>
#include <vector>
#include <thread>
#include <mutex>
#include <atomic>
#include <filesystem>
#include <cctype>
#include <cstring>
#include <fstream>
#include <iterator>
#include <memory>
#include <algorithm>

#include "imgui.h"
#include "imgui_impl_win32.h"
#include "imgui_impl_dx11.h"

#include "RomAnalyzer.h"
#include "RecompilerEngine.h"
#include "AndroidExporter.h"
#include "StudioLogo.h"
#include "RomPatcher.h"
#include "GameSummary.h"
#include "Localization.h"
#include "TaskRunner.h"
#include "ToolchainCheck.h"
#include "resource.h"

using StringList = std::vector<std::string>;

enum class LogCategory
{
    General,
    RomLoad,
    RecompileC,
    ExportAndroid,
    BuildApk,
    ErrorMsg
};

struct LogEntry
{
    LogCategory cat;
    std::string text;
};

static ID3D11Device* g_pd3dDevice = nullptr;
static ID3D11DeviceContext* g_pd3dDeviceContext = nullptr;
static IDXGISwapChain* g_pSwapChain = nullptr;
static UINT g_ResizeWidth = 0;
static UINT g_ResizeHeight = 0;
static ID3D11RenderTargetView* g_mainRenderTargetView = nullptr;

static std::shared_ptr<RomAnalyzer> g_analyzer;  // ROM cargada (o su copia parcheada); nullptr = ninguna
static std::string g_romPath;     // ROM original elegida
static std::string g_loadedPath;  // archivo analizado: la original o la copia parcheada
static std::string g_originalId;  // Game ID de la original: nombra su carpeta de mods
static std::string g_recompDir;
static std::string g_androidProjectDir;
static ExportTarget g_target = ExportTarget::Android;          // lo que elige el selector de destino
static ExportTarget g_exportedTarget = ExportTarget::Android;  // para quien se exporto el proyecto actual

static char g_keystoreBuf[512] = "E:/Programs/N64AndroidEmulator/keystore/keystore.jks";
static char g_keyAliasBuf[128] = "key0";
static char g_storePassBuf[128] = "";
static char g_keyPassBuf[128] = "";

// Lo que muestra la vista principal. Solo lo toca el hilo de la interfaz: las tareas devuelven sus resultados
static StudioState g_view;
static TaskRunner g_task;       // analisis, parches, recompilacion, exportacion y APK: una cada vez
static TaskRunner g_toolTask;   // comprobacion de herramientas
static std::vector<ToolStatus> g_tools;
static bool g_closeRequested = false;
static bool g_showLogTab = false;

static HWND g_mainHwnd = nullptr;
static StudioLogo g_logo;
static std::mutex g_logsMutex;
static std::vector<LogEntry> g_logs;
static size_t g_lastSectionStart = 0;
static bool g_scrollToBottom = false;

static ImVec4 getCategoryColor(LogCategory cat, const std::string& line)
{
    if (cat == LogCategory::ErrorMsg ||
        line.find("ERROR") != std::string::npos ||
        line.find("FAILED") != std::string::npos ||
        line.find("ld: error:") != std::string::npos)
    {
        return ImVec4(1.00f, 0.38f, 0.38f, 1.0f); // Rojo claro
    }
    switch (cat)
    {
        case LogCategory::RomLoad:
            return ImVec4(0.35f, 0.82f, 1.00f, 1.0f); // Azul cian
        case LogCategory::RecompileC:
            return ImVec4(0.68f, 0.65f, 1.00f, 1.0f); // Lavanda / Indigo suave
        case LogCategory::ExportAndroid:
            return ImVec4(0.35f, 0.92f, 0.58f, 1.0f); // Verde menta
        case LogCategory::BuildApk:
            return ImVec4(1.00f, 0.78f, 0.35f, 1.0f); // Dorado / Naranja
        default:
            return ImVec4(0.88f, 0.88f, 0.90f, 1.0f);
    }
}

static void startLogSection(LogCategory cat, const std::string& title)
{
    std::lock_guard < std::mutex > lock (g_logsMutex) ;
    g_lastSectionStart = g_logs.size();
    g_logs.push_back({ cat, "============================================================" });
    g_logs.push_back({ cat, "[ETAPA] " + title });
    g_logs.push_back({ cat, "============================================================" });
    g_scrollToBottom = true;
    if (g_mainHwnd) PostMessage(g_mainHwnd, WM_NULL, 0, 0);
}

static void appendLog(const std::string& msg, LogCategory cat = LogCategory::General)
{
    std::lock_guard < std::mutex > lock (g_logsMutex) ;
    g_logs.push_back({ cat, "> " + msg });
    g_scrollToBottom = true;
    if (g_mainHwnd) PostMessage(g_mainHwnd, WM_NULL, 0, 0);
}

static void appendLogsBatch(const StringList& batch, LogCategory cat)
{
    std::lock_guard < std::mutex > lock (g_logsMutex) ;
    for (const auto&line : batch)
    {
        g_logs.push_back({ cat, "> " + line });
    }
    g_scrollToBottom = true;
if (g_mainHwnd) PostMessage(g_mainHwnd, WM_NULL, 0, 0);
}

static std::string getExeDir()
{
    char buf[MAX_PATH] = { 0 };
    GetModuleFileNameA(nullptr, buf, MAX_PATH);
    return std::filesystem::path(buf).parent_path().string();
}

static std::string sanitizeId(const std::string& id)
{
    std::string out;
    for (char c : id)
    {
        if (std::isalnum(static_cast<unsigned char>(c)))
            out.push_back(c);
    }
    return out.empty() ? "N64PORT" : out;
}

static std::string openFileDialog(HWND owner, const char* filter, const char* title)
{
    std::string f(filter);
    for (size_t i = 0; i < f.size(); ++i) { if (f[i] == '|') f[i] = '\0'; }
    f.push_back('\0');
    f.push_back('\0');
    char fileName[MAX_PATH] = { 0 };
    OPENFILENAMEA ofn;
    ZeroMemory(&ofn, sizeof(ofn));
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = owner;
    ofn.lpstrFilter = f.data();
    ofn.lpstrFile = fileName;
    ofn.nMaxFile = MAX_PATH;
    ofn.lpstrTitle = title;
    ofn.Flags = OFN_PATHMUSTEXIST | OFN_FILEMUSTEXIST | OFN_NOCHANGEDIR;
    if (GetOpenFileNameA(&ofn))
        return std::string(fileName);
    return "";
}

static std::string saveFileDialog(HWND owner, const char* filter, const char* defExt, const char* defaultName)
{
    char fileName[MAX_PATH] = { 0 };
    if (defaultName)
        strncpy_s(fileName, defaultName, MAX_PATH - 1);
    OPENFILENAMEA ofn;
    ZeroMemory(&ofn, sizeof(ofn));
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = owner;
    ofn.lpstrFilter = filter;
    ofn.lpstrFile = fileName;
    ofn.nMaxFile = MAX_PATH;
    ofn.lpstrDefExt = defExt;
    ofn.Flags = OFN_OVERWRITEPROMPT | OFN_NOCHANGEDIR;
    if (GetSaveFileNameA(&ofn))
        return std::string(fileName);
    return "";
}

static void copyLogsToClipboard(HWND hwnd, bool onlyLastSection)
{
    std::string all;
    {
        std::lock_guard < std::mutex > lock (g_logsMutex) ;
        size_t startIdx = (onlyLastSection && g_lastSectionStart < g_logs.size()) ? g_lastSectionStart : 0;
        for (size_t i = startIdx; i < g_logs.size(); ++i)
            all += g_logs[i].text + "\r\n";
    }
    if (all.empty() || !OpenClipboard(hwnd))
        return;
    EmptyClipboard();
    HGLOBAL hGlob = GlobalAlloc(GMEM_MOVEABLE, all.size() + 1);
    if (hGlob)
    {
        void* ptr = GlobalLock(hGlob);
        if (ptr)
        {
            std::memcpy(ptr, all.c_str(), all.size() + 1);
            GlobalUnlock(hGlob);
            SetClipboardData(CF_TEXT, hGlob);
        }
        else
        {
            GlobalFree(hGlob);
        }
    }
    CloseClipboard();
}

static void CreateRenderTarget()
{
    ID3D11Texture2D* pBackBuffer = nullptr;
    g_pSwapChain->GetBuffer(0, IID_PPV_ARGS(&pBackBuffer));
    if (pBackBuffer)
    {
        g_pd3dDevice->CreateRenderTargetView(pBackBuffer, nullptr, &g_mainRenderTargetView);
        pBackBuffer->Release();
    }
}

static void CleanupRenderTarget()
{
    if (g_mainRenderTargetView)
    {
        g_mainRenderTargetView->Release();
        g_mainRenderTargetView = nullptr;
    }
}

static bool CreateDeviceD3D(HWND hWnd)
{
    DXGI_SWAP_CHAIN_DESC sd;
    ZeroMemory(&sd, sizeof(sd));
    sd.BufferCount = 2;
    sd.BufferDesc.Width = 0;
    sd.BufferDesc.Height = 0;
    sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.BufferDesc.RefreshRate.Numerator = 60;
    sd.BufferDesc.RefreshRate.Denominator = 1;
    sd.Flags = DXGI_SWAP_CHAIN_FLAG_ALLOW_MODE_SWITCH;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.OutputWindow = hWnd;
    sd.SampleDesc.Count = 1;
    sd.SampleDesc.Quality = 0;
    sd.Windowed = TRUE;
    sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;

    D3D_FEATURE_LEVEL featureLevel;
    const D3D_FEATURE_LEVEL featureLevelArray[2] = { D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_0 };
    HRESULT res = D3D11CreateDeviceAndSwapChain(
        nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0,
        featureLevelArray, 2, D3D11_SDK_VERSION, &sd, &g_pSwapChain,
        &g_pd3dDevice, &featureLevel, &g_pd3dDeviceContext);
    if (res == DXGI_ERROR_UNSUPPORTED)
    {
        res = D3D11CreateDeviceAndSwapChain(
            nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0,
            featureLevelArray, 2, D3D11_SDK_VERSION, &sd, &g_pSwapChain,
            &g_pd3dDevice, &featureLevel, &g_pd3dDeviceContext);
    }
    if (res != S_OK)
        return false;

    CreateRenderTarget();
    return true;
}

static void CleanupDeviceD3D()
{
    CleanupRenderTarget();
    if (g_pSwapChain) { g_pSwapChain->Release(); g_pSwapChain = nullptr; }
    if (g_pd3dDeviceContext) { g_pd3dDeviceContext->Release(); g_pd3dDeviceContext = nullptr; }
    if (g_pd3dDevice) { g_pd3dDevice->Release(); g_pd3dDevice = nullptr; }
}

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

static LRESULT WINAPI WndProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam)
{
    if (ImGui_ImplWin32_WndProcHandler(hWnd, msg, wParam, lParam))
        return true;

switch (msg)
{
    case WM_SIZE:
        if (wParam == SIZE_MINIMIZED)
            return 0;
        g_ResizeWidth = (UINT)LOWORD(lParam);
        g_ResizeHeight = (UINT)HIWORD(lParam);
        return 0;
    case WM_SYSCOMMAND:
        if ((wParam & 0xfff0) == SC_KEYMENU)
            return 0;
        break;
    case WM_CLOSE:
        // Con una tarea en marcha se cancela y la ventana se cierra cuando termine de detenerse
        if (g_task.busy())
        {
            g_closeRequested = true;
            g_task.cancel();
            return 0;
        }
        break;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
}
return DefWindowProcW(hWnd, msg, wParam, lParam);
}

// Icono incrustado, al tamano que Windows usa para la barra de titulo (pequeno) o la barra de tareas (grande)
static HICON loadAppIcon(HINSTANCE instance, bool big)
{
    // La aplicacion no declara soporte DPI: Windows le da medidas a 96 ppp y ampliaria el icono ya reducido
    DEVMODEW mode{};
    mode.dmSize = sizeof(mode);
    int scale = 100;
    const int logicalWidth = GetSystemMetrics(SM_CXSCREEN);
    if (logicalWidth > 0 && EnumDisplaySettingsW(nullptr, ENUM_CURRENT_SETTINGS, &mode))
        scale = std::max(100, MulDiv(static_cast<int>(mode.dmPelsWidth), 100, logicalWidth));
    return static_cast<HICON>(LoadImageW(instance, MAKEINTRESOURCEW(IDI_APPICON), IMAGE_ICON,
        MulDiv(GetSystemMetrics(big ? SM_CXICON : SM_CXSMICON), scale, 100),
        MulDiv(GetSystemMetrics(big ? SM_CYICON : SM_CYSMICON), scale, 100), LR_DEFAULTCOLOR));
}

// ---- Tema N64: gris de la consola, bordes nitidos de 3 px y los colores clasicos en los botones ----
static ImVec4 rgb(unsigned hex, float alpha = 1.0f)
{
    return ImVec4(((hex >> 16) & 0xFFu) / 255.0f, ((hex >> 8) & 0xFFu) / 255.0f, (hex & 0xFFu) / 255.0f, alpha);
}

static const ImVec4 N64_CONSOLE = rgb(0x2B2D31);  // fondo
static const ImVec4 N64_PANEL = rgb(0x34373D);    // paneles
static const ImVec4 N64_YELLOW = rgb(0xF2B91E);   // titulos de seccion (botones C)

// Pareja de PopStyleColor(3). Colores segun la accion: ver GameSummary.h
void pushN64Button(N64Button kind)
{
    static const unsigned shades[3][3] = {  // normal, encima, pulsado
        { 0x1F55C0, 0x2B69DE, 0x17418F },
        { 0x1D8139, 0x259C47, 0x155F2A },
        { 0xBE2A2F, 0xDA3A3F, 0x8E1F23 },
    };
    const unsigned* shade = shades[static_cast<int>(kind)];
    ImGui::PushStyleColor(ImGuiCol_Button, rgb(shade[0]));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, rgb(shade[1]));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, rgb(shade[2]));
}

static void applyN64Theme()
{
    ImGui::StyleColorsDark();
    ImGuiStyle& style = ImGui::GetStyle();
    style.WindowRounding = style.ChildRounding = style.FrameRounding = style.PopupRounding = 0.0f;
    style.ScrollbarRounding = style.GrabRounding = style.TabRounding = 0.0f;
    style.WindowBorderSize = 0.0f;  // la ventana principal ya tiene el marco de Windows
    style.ChildBorderSize = style.FrameBorderSize = style.PopupBorderSize = 3.0f;
    style.WindowPadding = ImVec2(10.0f, 10.0f);
    style.FramePadding = ImVec2(6.0f, 5.0f);
    style.ItemSpacing = ImVec2(8.0f, 7.0f);
    style.DisabledAlpha = 0.55f;

    ImVec4* c = style.Colors;
    const ImVec4 outline = rgb(0x151619), inset = rgb(0x222428), raised = rgb(0x4A4F59);
    c[ImGuiCol_Text] = rgb(0xECEDEF);
    c[ImGuiCol_TextDisabled] = rgb(0xA6ABB5);
    c[ImGuiCol_WindowBg] = N64_CONSOLE;
    c[ImGuiCol_ChildBg] = N64_PANEL;
    c[ImGuiCol_PopupBg] = N64_PANEL;
    c[ImGuiCol_Border] = outline;
    c[ImGuiCol_BorderShadow] = rgb(0x000000, 0.0f);
    c[ImGuiCol_FrameBg] = inset;
    c[ImGuiCol_FrameBgHovered] = rgb(0x2C2F35);
    c[ImGuiCol_FrameBgActive] = rgb(0x353941);
    c[ImGuiCol_Button] = raised;
    c[ImGuiCol_ButtonHovered] = rgb(0x5B616D);
    c[ImGuiCol_ButtonActive] = rgb(0x3B3F47);
    c[ImGuiCol_Header] = rgb(0x1F55C0, 0.55f);
    c[ImGuiCol_HeaderHovered] = rgb(0x1F55C0, 0.75f);
    c[ImGuiCol_HeaderActive] = rgb(0x1F55C0);
    c[ImGuiCol_Separator] = rgb(0x575C66);
    c[ImGuiCol_SeparatorHovered] = rgb(0x2B69DE);
    c[ImGuiCol_SeparatorActive] = N64_YELLOW;
    c[ImGuiCol_ScrollbarBg] = inset;
    c[ImGuiCol_ScrollbarGrab] = raised;
    c[ImGuiCol_ScrollbarGrabHovered] = rgb(0x5B616D);
    c[ImGuiCol_ScrollbarGrabActive] = rgb(0x6C7380);
    c[ImGuiCol_TableHeaderBg] = inset;
    c[ImGuiCol_TableBorderStrong] = outline;
    c[ImGuiCol_TableBorderLight] = rgb(0x4A4E56);
    c[ImGuiCol_TableRowBg] = rgb(0x000000, 0.0f);
    c[ImGuiCol_TableRowBgAlt] = rgb(0xFFFFFF, 0.04f);
    c[ImGuiCol_TextSelectedBg] = rgb(0x2B69DE, 0.60f);
    c[ImGuiCol_CheckMark] = N64_YELLOW;
    c[ImGuiCol_NavCursor] = N64_YELLOW;
}

// Panel de inicio: el logo completo, centrado y ajustado al espacio disponible
static void drawStartPanel()
{
    const char* hint = T("Selecciona una ROM de Nintendo 64 para empezar");
    const ImVec2 area = ImGui::GetContentRegionAvail();
    const float lineHeight = ImGui::GetTextLineHeightWithSpacing();
    float height = std::min(area.y - lineHeight - 4.0f, 560.0f);
    height = std::min(height, area.x / g_logo.fullAspect);
    if (g_logo.full && height > 40.0f)
    {
        const float width = height * g_logo.fullAspect;
        const ImVec2 start = ImGui::GetCursorPos();
        const float top = start.y + std::max(0.0f, (area.y - height - lineHeight) * 0.5f);
        ImGui::SetCursorPos(ImVec2(start.x + std::max(0.0f, (area.x - width) * 0.5f), top));
        ImGui::Image((ImTextureID)(intptr_t)g_logo.full, ImVec2(width, height));
        ImGui::SetCursorPosX(start.x + std::max(0.0f, (area.x - ImGui::CalcTextSize(hint).x) * 0.5f));
    }
    ImGui::TextDisabled("%s", hint);
}

// ---- Tareas en segundo plano ------------------------------------------------------------------
// Cada accion prepara los datos en el hilo de la interfaz, trabaja en otro hilo y publica el resultado de vuelta
static void setNotice(Notice::Kind kind, const std::string& title, const std::string& detail = {})
{
    g_view.notice = { kind, title, detail };
}

// Primer error de un registro, sin el prefijo
static std::string firstError(const StringList& logs)
{
    for (const std::string& line : logs)
    {
        if (line.rfind("ERROR", 0) != 0) continue;
        const size_t at = line.find(": ");
        return at == std::string::npos ? line : line.substr(at + 2);
    }
    return "Revisa el registro técnico.";
}

// Explica en llano por que fallo Gradle
static std::string explainBuildError(const StringList& logs)
{
    static const char* const causes[][2] = {
        { "SDK location not found", "Gradle no encuentra el Android SDK: revisa sdk.dir en templates/android_ndk/local.properties." },
        { "NDK not configured", "Falta el NDK de Android que pide el proyecto." },
        { "did not have a source.properties", "La instalación del NDK está incompleta: reinstálalo desde el SDK Manager." },
        { "keystore password was incorrect", "La contraseña del keystore no es correcta." },
        { "Keystore was tampered with", "La contraseña del keystore no es correcta." },
        { "No key with alias", "El alias de la clave no existe en ese keystore." },
        { "Cannot recover key", "La contraseña de la clave no es correcta." },
        { "There is not enough space", "No queda espacio en disco." },
        { "No space left on device", "No queda espacio en disco." },
        { "Could not resolve", "Gradle no pudo descargar una dependencia: comprueba la conexión a internet." },
        { "ld: error:", "Falló el enlazado del código nativo. Vuelve a exportar el proyecto antes de compilar." },
        { "ninja: build stopped", "Falló la compilación del código nativo." },
        { "JAVA_HOME", "Hay un problema con Java: revisa la variable de entorno JAVA_HOME." },
    };
    for (const auto& cause : causes)
        for (const std::string& line : logs)
            if (line.find(cause[0]) != std::string::npos) return cause[1];
    return firstError(logs);
}

// `stage` < 0: la tarea no pertenece a ninguna etapa
static void startTask(const std::string& title, int stage, TaskRunner::Work work)
{
    if (stage >= 0) g_view.stages[stage] = StageState::Running;
    g_view.notice = {};
    g_task.start(title, std::move(work), [stage](const std::string& reason) {
        if (stage >= 0) g_view.stages[stage] = StageState::Failed;
        appendLog("ERROR: " + reason, LogCategory::ErrorMsg);
        setNotice(Notice::Error, "La tarea se detuvo por un error inesperado.", reason);
    });
}

// Estado final de una etapa que produce archivos (recompilar, exportar, APK)
static bool finishStage(StageId stage, bool ok, bool cancelled, const std::string& what, const std::string& reason)
{
    g_view.stages[stage] = ok ? StageState::Done : cancelled ? StageState::Cancelled : StageState::Failed;
    if (ok) return true;
    if (cancelled) setNotice(Notice::Info, "Tarea cancelada.", what + " se ha detenido antes de terminar.");
    else
    {
        appendLog("ERROR: " + what + " no se completó.", LogCategory::ErrorMsg);
        setNotice(Notice::Error, what + " no se completó.", reason);
    }
    return false;
}

static void resetStagesAfter(int stage)
{
    for (int i = stage + 1; i < StageCount; ++i) g_view.stages[i] = StageState::Pending;
}

struct Analysis
{
    std::shared_ptr<RomAnalyzer> analyzer;
    std::vector<ModPatch> patches;
    std::vector<ModEntry> mods;
    std::filesystem::path logo;
};

// En el hilo de trabajo. false: no se reconoce la ROM o se ha cancelado
// `checkMods`: ademas prueba los parches con esta ROM (solo con la original: es la base de la copia parcheada)
static bool analyzeInBackground(const std::string& path, TaskProgress& progress, Analysis& out, bool checkMods)
{
    if (checkMods) progress.range(0.0f, 0.9f);
    auto analyzer = std::make_shared<RomAnalyzer>();
    analyzer->setTask(&progress);
    const bool ok = analyzer->loadRom(path);
    analyzer->setTask(nullptr);
    if (!ok) return false;
    const RomHeader& header = analyzer->getHeader();
    const std::string id = sanitizeId(header.gameId);
    const std::filesystem::path root = findModsRoot(getExeDir());
    out.patches = scanModPatches(root, id);
    if (checkMods && !out.patches.empty())
    {
        progress.range(0.9f, 1.0f);
        progress.step("Comprobando los parches de mods", 0.0f, 1.0f);
        checkModPatches(out.patches, analyzer->getRomData(), &progress);
        if (progress.cancelled()) return false;
    }
    out.mods = scanModEntries(root, id, header.crc1, header.crc2);
    out.logo = findGameLogoFile(getExeDir(), id);
    out.analyzer = analyzer;
    return true;
}

// Deja la ROM analizada como la cargada; lo hecho con la anterior (codigo C, proyecto) ya no vale. Con `applied`
// (copia parcheada) se conserva la lista de mods de la original
static void syncExistingArtifacts(bool logFound)
{
    if (!g_view.loaded) return;
    const std::filesystem::path exeDir = getExeDir();
    const std::string id = sanitizeId(g_view.header.gameId);
    std::error_code ec;

    const std::filesystem::path recompDir = exeDir / "recomp_out" / id;
    if (std::filesystem::exists(recompDir / "funcs.h", ec))
    {
        g_recompDir = recompDir.string();
        g_view.stages[StageRecompile] = StageState::Done;
        if (g_view.recompiled.functions == 0)
        {
            g_view.recompiled.functions = g_view.detected;
            g_view.recompiled.compiled = g_view.detected;
        }
        if (logFound) appendLog("Detectado codigo C previo en: " + g_recompDir, LogCategory::RecompileC);
    }
    else
    {
        g_recompDir.clear();
        g_view.stages[StageRecompile] = StageState::Pending;
    }

    const std::filesystem::path projDir = (g_target == ExportTarget::Windows)
        ? (exeDir / "win_projects" / id)
        : (exeDir / "android_projects" / (id + (g_target == ExportTarget::Quest ? "_Quest" : "")));

    if (!g_recompDir.empty() && std::filesystem::exists(projDir / "CMakeLists.txt", ec))
    {
        g_androidProjectDir = projDir.string();
        g_exportedTarget = g_target;
        g_view.stages[StageExport] = StageState::Done;
        if (logFound) appendLog("Detectado proyecto exportado en: " + g_androidProjectDir, LogCategory::ExportAndroid);
    }
    else
    {
        g_androidProjectDir.clear();
        g_view.stages[StageExport] = StageState::Pending;
    }

    const std::filesystem::path outBin = (g_target == ExportTarget::Windows)
        ? (exeDir / "win_out" / id / (id + ".exe"))
        : (exeDir / "apk_out" / (id + (g_target == ExportTarget::Quest ? "_Quest.apk" : ".apk")));

    if (!g_androidProjectDir.empty() && std::filesystem::exists(outBin, ec))
    {
        g_view.apkPath = outBin.string();
        g_view.stages[StageApk] = StageState::Done;
        if (logFound) appendLog("Detectado ejecutable/APK previo en: " + g_view.apkPath, LogCategory::BuildApk);
    }
    else
    {
        g_view.apkPath.clear();
        g_view.stages[StageApk] = StageState::Pending;
    }
}

static void publishAnalysis(const Analysis& result, const std::string& path, const std::vector<std::string>& applied)
{
    g_analyzer = result.analyzer;
    g_loadedPath = path;
    g_recompDir.clear();
    g_androidProjectDir.clear();

    if (applied.empty())
    {
        std::vector<char> selected(result.patches.size(), 0);
        for (size_t i = 0; i < result.patches.size(); ++i)
            for (size_t j = 0; j < g_view.patches.size(); ++j)
                if (g_view.patches[j].path == result.patches[i].path) selected[i] = g_view.selected[j];
        g_view.patches = result.patches;
        g_view.selected = std::move(selected);
        g_view.mods = result.mods;
        g_originalId = sanitizeId(result.analyzer->getHeader().gameId);
        for (const ModPatch& mod : g_view.patches)
        {
            const std::string name = "Parche " + mod.mod + " / " + mod.file;
            if (!mod.problem.empty()) appendLog(name + ": no sirve para esta ROM (" + mod.problem + ")", LogCategory::RomLoad);
            if (!mod.warning.empty()) appendLog(name + ": " + mod.warning, LogCategory::RomLoad);
            for (const std::string& twin : mod.twins) appendLog(name + ": mismo resultado que " + twin, LogCategory::RomLoad);
        }
    }
    g_view.loaded = true;
    g_view.header = result.analyzer->getHeader();
    g_view.detected = result.analyzer->getTotalFunctions();
    g_view.recompiled = {};
    g_view.coverage = {};
    g_view.applied = applied;
    g_view.apkPath.clear();
    g_view.stages[StageRom] = StageState::Done;
    g_view.stages[StageMods] = applied.empty() ? StageState::Pending : StageState::Done;
    resetStagesAfter(StageMods);
    if (g_view.gameLogo) { g_view.gameLogo->Release(); g_view.gameLogo = nullptr; }
    if (!result.logo.empty()) g_view.gameLogo = loadImageTexture(g_pd3dDevice, result.logo.c_str(), 256);

    appendLog("Cabecera leida: " + g_view.header.title, LogCategory::RomLoad);
    appendLog("Escaneo automatico completado: " + std::to_string(g_view.detected) + " funciones MIPS.", LogCategory::RomLoad);
    appendLogsBatch(result.analyzer->getDetectionLog(), LogCategory::RomLoad);
    if (!g_view.patches.empty())
        appendLog("Mods: " + std::to_string(g_view.patches.size()) + " parches en mods/" + g_originalId + "/ (Traducciones y Hacks).", LogCategory::RomLoad);
    if (!g_romPath.empty())
        writeConfig(std::filesystem::path(getExeDir()) / "studio_config.ini", "ultima_rom", g_romPath);
    syncExistingArtifacts(true);
}

// Analiza la ROM original (`applied` vacio) o vuelve a analizar el archivo ya cargado
static void startRomAnalysis(const std::string& path, const std::vector<std::string>& applied = {})
{
    startLogSection(LogCategory::RomLoad, "CARGA Y ANALISIS DE ROM");
    appendLog("Archivo: " + path, LogCategory::RomLoad);
    const StageState previous = g_view.stages[StageRom];
    startTask("Analizando la ROM", StageRom, [path, applied, previous](TaskProgress& progress) -> TaskRunner::Done {
        auto result = std::make_shared<Analysis>();
        const bool ok = analyzeInBackground(path, progress, *result, applied.empty());
        const bool cancelled = !ok && progress.cancelled();
        return [=]() {
            if (ok)
            {
                if (applied.empty()) g_romPath = path;
                publishAnalysis(*result, path, applied);
                setNotice(Notice::Success, "ROM analizada: " + std::to_string(g_view.detected) + " funciones detectadas.",
                          "Siguiente paso: marca los mods que quieras (opcional) y recompila a código C.");
                return;
            }
            g_view.stages[StageRom] = g_view.loaded ? previous : cancelled ? StageState::Cancelled : StageState::Failed;
            const std::string kept = g_view.loaded ? "Sigue cargada la ROM anterior." : "";
            if (cancelled) setNotice(Notice::Info, "Análisis cancelado.", kept);
            else
            {
                appendLog("ERROR: No se pudo cargar o reconocer la ROM.", LogCategory::ErrorMsg);
                setNotice(Notice::Error, "No se reconoce el archivo como una ROM de Nintendo 64.", kept);
            }
        };
    });
}

// Aplica los parches marcados, en el orden de la lista, a una copia de la ROM y la analiza. La original no se toca
static void startApplyPatches()
{
    std::vector<ModPatch> chosen;
    for (size_t i = 0; i < g_view.patches.size(); ++i)
        if (g_view.selected[i]) chosen.push_back(g_view.patches[i]);
    if (chosen.empty()) return;
    startLogSection(LogCategory::RomLoad, "APLICAR MODS A UNA COPIA DE LA ROM");
    const std::string original = g_romPath;
    const std::filesystem::path folder = std::filesystem::path(getExeDir()) / "mod_rom";
    const std::filesystem::path copy = folder / (g_originalId + "_mods.z64");
    const std::filesystem::path draft = folder / (g_originalId + "_mods.tmp.z64");
    startTask("Aplicando parches", StageMods, [=](TaskProgress& progress) -> TaskRunner::Done {
        auto result = std::make_shared<Analysis>();
        std::vector<std::string> applied;
        std::string problem;
        std::error_code ec;
        progress.range(0.0f, 0.1f);
        std::ifstream in(original, std::ios::binary);
        std::vector<uint8_t> rom((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        if (rom.size() < 0x1000) problem = "No se pudo leer la ROM original.";
        else RomAnalyzer().normalizeToBigEndian(rom);
        for (size_t i = 0; i < chosen.size() && problem.empty() && !progress.cancelled(); ++i)
        {
            const ModPatch& mod = chosen[i];
            const std::string name = mod.mod + " / " + mod.file;
            progress.step("Aplicando " + mod.file, static_cast<float>(i) / chosen.size(), static_cast<float>(i + 1) / chosen.size());
            std::ifstream patchFile(mod.path, std::ios::binary);
            const std::vector<uint8_t> patch((std::istreambuf_iterator<char>(patchFile)), std::istreambuf_iterator<char>());
            std::vector<uint8_t> out;
            std::string notes, error;
            if (patch.empty() || !applyRomPatch(rom, patch, out, notes, error))
                problem = name + ": " + (patch.empty() ? "no se pudo leer el parche" : error);
            else
            {
                rom.swap(out);
                applied.push_back(name);
                appendLog("Aplicado: " + name + (notes.empty() ? "" : " (" + notes + ")"), LogCategory::RomLoad);
            }
        }
        if (problem.empty() && !progress.cancelled())
        {
            std::filesystem::create_directories(folder, ec);
            std::ofstream out(draft, std::ios::binary | std::ios::trunc);
            out.write(reinterpret_cast<const char*>(rom.data()), static_cast<std::streamsize>(rom.size()));
            out.close();
            if (!out) problem = "No se pudo escribir la copia parcheada en " + folder.string();
        }
        bool ok = false;
        if (problem.empty() && !progress.cancelled())
        {
            progress.range(0.1f, 1.0f);
            if (analyzeInBackground(draft.string(), progress, *result, false))
            {
                std::filesystem::rename(draft, copy, ec);
                if (ec) problem = "No se pudo guardar la copia parcheada: " + ec.message();
                else ok = true;
            }
            else if (!progress.cancelled()) problem = "La ROM parcheada no se reconoce.";
        }
        if (!ok) std::filesystem::remove(draft, ec);
        const bool cancelled = !ok && progress.cancelled();
        return [=]() {
            if (ok)
            {
                appendLog("Copia temporal: " + copy.string(), LogCategory::RomLoad);
                publishAnalysis(*result, copy.string(), applied);
                setNotice(Notice::Success, std::to_string(applied.size()) + " parche(s) aplicados a una copia de la ROM.",
                          "La ROM original no se ha modificado. Siguiente paso: recompilar a código C.");
                return;
            }
            g_view.stages[StageMods] = g_view.applied.empty() ? (cancelled ? StageState::Cancelled : StageState::Failed) : StageState::Done;
            if (cancelled) setNotice(Notice::Info, "Aplicación de parches cancelada.", "Sigue cargada la ROM anterior.");
            else
            {
                appendLog("ERROR: " + problem, LogCategory::ErrorMsg);
                appendLog("No se ha cambiado nada: sigue cargada la ROM anterior.", LogCategory::ErrorMsg);
                setNotice(Notice::Error, "No se pudieron aplicar los parches. Sigue cargada la ROM anterior.", problem);
            }
        };
    });
}

static void startExportSymbols(const std::string& path)
{
    startLogSection(LogCategory::RomLoad, "EXPORTACION DE SIMBOLOS .TOML");
    const std::shared_ptr<RomAnalyzer> analyzer = g_analyzer;
    startTask("Exportando símbolos", -1, [analyzer, path](TaskProgress& progress) -> TaskRunner::Done {
        progress.step("Generando el mapa de símbolos", 0.0f, 1.0f);
        const bool ok = analyzer->exportToml(path, &progress);
        const bool cancelled = !ok && progress.cancelled();
        return [=]() {
            if (ok)
            {
                appendLog("Mapa de simbolos exportado a: " + path, LogCategory::RomLoad);
                setNotice(Notice::Success, "Mapa de símbolos exportado.", path);
            }
            else if (cancelled) setNotice(Notice::Info, "Exportación de símbolos cancelada.");
            else
            {
                appendLog("ERROR: No se pudo exportar el archivo .toml", LogCategory::ErrorMsg);
                setNotice(Notice::Error, "No se pudo exportar el mapa de símbolos.", path);
            }
        };
    });
}

static void startRecompile()
{
    startLogSection(LogCategory::RecompileC, "RECOMPILACION A CODIGO C");
    const std::string outDir = (std::filesystem::path(getExeDir()) / "recomp_out" / sanitizeId(g_view.header.gameId)).string();
    appendLog("Iniciando recompilacion en: " + outDir, LogCategory::RecompileC);
    const std::shared_ptr<RomAnalyzer> analyzer = g_analyzer;
    g_recompDir.clear();
    g_androidProjectDir.clear();
    g_view.recompiled = {};
    g_view.coverage = {};
    resetStagesAfter(StageRecompile);
    startTask("Recompilando a C", StageRecompile, [analyzer, outDir](TaskProgress& progress) -> TaskRunner::Done {
        auto logs = std::make_shared<StringList>();
        RecompilerEngine::Stats stats;
        const bool ok = RecompilerEngine::recompileRom(*analyzer, outDir, *logs, &progress, &stats);
        const bool cancelled = !ok && progress.cancelled();
        return [=]() {
            appendLogsBatch(*logs, LogCategory::RecompileC);
            if (!finishStage(StageRecompile, ok, cancelled, "La recompilación a C", firstError(*logs))) return;
            g_recompDir = outDir;
            g_view.recompiled = stats;
            appendLog("Recompilacion completada exitosamente.", LogCategory::RecompileC);
            const size_t missing = stats.functions - stats.compiled;
            setNotice(Notice::Success, "Código C generado: " + std::to_string(stats.compiled) + " funciones compiladas.",
                      (missing ? std::to_string(missing) + " sin traducir a C (en el APK se interpretan o quedan vacías). " : std::string()) +
                      "Siguiente paso: exportar el proyecto Android.");
        };
    });
}

static void startExportAndroid()
{
    const ExportTarget target = g_target;
    startLogSection(LogCategory::ExportAndroid, target == ExportTarget::Windows ? "EXPORTACION DE PROYECTO WINDOWS (CMAKE + MSVC)"
                    : target == ExportTarget::Quest ? "EXPORTACION DE PROYECTO META QUEST (OPENXR)" : "EXPORTACION DE PROYECTO ANDROID NDK");
    const std::filesystem::path exeDir = getExeDir();
    std::filesystem::path tpl = exeDir / "templates" / "android_ndk";
    if (!std::filesystem::exists(tpl)) tpl = exeDir / "templates" / "android";
    const std::string tplDir = tpl.string(), source = g_recompDir;
    const std::string out = target == ExportTarget::Windows ? (exeDir / "win_projects" / sanitizeId(g_view.header.gameId)).string()
        : (exeDir / "android_projects" / (sanitizeId(g_view.header.gameId) + (target == ExportTarget::Quest ? "_Quest" : ""))).string();
    const RomHeader header = g_view.header;
    g_androidProjectDir.clear();
    resetStagesAfter(StageExport);
    startTask(target == ExportTarget::Windows ? "Exportando el proyecto Windows" : "Exportando el proyecto Android", StageExport, [=](TaskProgress& progress) -> TaskRunner::Done {
        auto logs = std::make_shared<StringList>();
        auto cover = std::make_shared<ExportCoverage>();
        const bool ok = (setSelectedHdTextures(g_view.selectedTextures), exportAndroidProject(tplDir, source, out, header, *logs, &progress, cover.get(), target));
        const bool cancelled = !ok && progress.cancelled();
        return [=]() {
            appendLogsBatch(*logs, LogCategory::ExportAndroid);
            if (!finishStage(StageExport, ok, cancelled, target == ExportTarget::Windows ? "La exportación del proyecto Windows" : "La exportación del proyecto Android", firstError(*logs))) return;
            g_androidProjectDir = out;
            g_exportedTarget = target;
            g_view.coverage = *cover;
            setNotice(Notice::Success, target == ExportTarget::Windows ? "Proyecto Windows listo." : target == ExportTarget::Quest ? "Proyecto Meta Quest listo." : "Proyecto Android listo.", out);
        };
    });
}

// Windows: compila el proyecto de CMake con MSVC y deja win_out/<ID>/<ID>.exe con su carpeta assets
static void startBuildExe()
{
    startLogSection(LogCategory::BuildApk, "COMPILACION DE EXE (MSVC)");
    const std::string project = g_androidProjectDir;
    const std::string id = sanitizeId(g_view.header.gameId);
    const std::string outDir = (std::filesystem::path(getExeDir()) / "win_out" / id).string();
    const std::string exe = (std::filesystem::path(outDir) / (id + ".exe")).string();
    g_view.apkPath.clear();
    startTask("Compilando el .exe", StageApk, [=](TaskProgress& progress) -> TaskRunner::Done {
        auto logs = std::make_shared<StringList>();
        const bool ok = buildWindowsExe(project, outDir, id, *logs, &progress);
        const bool cancelled = !ok && progress.cancelled();
        return [=]() {
            appendLogsBatch(*logs, LogCategory::BuildApk);
            if (!finishStage(StageApk, ok, cancelled, "La compilación del .exe", firstError(*logs))) return;
            g_view.apkPath = exe;
            std::error_code ec;
            const double megabytes = static_cast<double>(std::filesystem::file_size(exe, ec)) / (1024.0 * 1024.0);
            char size[32] = "";
            if (!ec) std::snprintf(size, sizeof(size), " (%.1f MB)", megabytes);
            setNotice(Notice::Success, "Juego para Windows compilado" + std::string(size) + ".", exe);
        };
    });
}

static void startBuildApk()
{
    if (g_exportedTarget == ExportTarget::Windows) { startBuildExe(); return; }
    startLogSection(LogCategory::BuildApk, "COMPILACION DE APK (GRADLE)");
    const std::string project = g_androidProjectDir;
    const std::string apk = (std::filesystem::path(getExeDir()) / "apk_out" / (sanitizeId(g_view.header.gameId) + (g_exportedTarget == ExportTarget::Quest ? "_Quest" : "") + ".apk")).string();
    const std::string keystore = g_keystoreBuf, alias = g_keyAliasBuf, storePass = g_storePassBuf, keyPass = g_keyPassBuf;
    g_view.apkPath.clear();
    startTask("Compilando el APK", StageApk, [=](TaskProgress& progress) -> TaskRunner::Done {
        auto logs = std::make_shared<StringList>();
        const bool ok = buildAndroidApk(project, apk, keystore, alias, storePass, keyPass, *logs, &progress);
        const bool cancelled = !ok && progress.cancelled();
        return [=]() {
            appendLogsBatch(*logs, LogCategory::BuildApk);
            if (!finishStage(StageApk, ok, cancelled, "La compilación del APK", explainBuildError(*logs))) return;
            g_view.apkPath = apk;
            std::error_code ec;
            const double megabytes = static_cast<double>(std::filesystem::file_size(apk, ec)) / (1024.0 * 1024.0);
            char size[32] = "";
            if (!ec) std::snprintf(size, sizeof(size), " (%.1f MB)", megabytes);
            setNotice(Notice::Success, "APK compilado" + std::string(size) + ".", apk);
        };
    });
}

// ---- Dispositivos ADB e instalacion directa -----------------------------------------------------
static std::vector<AdbDevice> g_adbDevices;
static std::string g_adbSelected;  // serial del dispositivo elegido
static std::string g_adbProblem;   // por que no hay lista (adb.exe ausente, adb no responde...)
static TaskRunner g_adbTask;
static std::chrono::steady_clock::time_point g_adbLastRefresh{};
static bool g_adbFirstRefresh = true;

static const AdbDevice* selectedAdbDevice()
{
    for (const AdbDevice& d : g_adbDevices) if (d.serial == g_adbSelected) return &d;
    return nullptr;
}

static void startAdbRefresh()
{
    const std::string appDir = getExeDir();
    g_adbLastRefresh = std::chrono::steady_clock::now();
    g_adbTask.start("Buscando dispositivos ADB", [appDir](TaskProgress&) -> TaskRunner::Done {
        auto devices = std::make_shared<std::vector<AdbDevice>>();
        std::string error;
        const std::string adb = findAdbExe(appDir);
        const bool ok = !adb.empty() && listAdbDevices(adb, *devices, error);
        if (adb.empty()) error = "No se encuentra adb.exe";
        return [devices, error, ok]() {
            g_adbProblem = ok ? std::string() : error;
            if (!ok) { g_adbDevices.clear(); g_adbSelected.clear(); return; }
            g_adbDevices = *devices;
            if (selectedAdbDevice()) return;  // se conserva el elegido mientras siga conectado
            g_adbSelected.clear();
            for (const AdbDevice& d : g_adbDevices) if (d.ready()) { g_adbSelected = d.serial; break; }
            if (g_adbSelected.empty() && !g_adbDevices.empty()) g_adbSelected = g_adbDevices.front().serial;
        };
    }, [](const std::string& reason) { g_adbProblem = reason; });
}

// Instala el APK compilado en el dispositivo elegido y, si `launch`, abre el juego
static void startAdbInstall(bool launch)
{
    const AdbDevice* device = selectedAdbDevice();
    if (!device || !device->ready() || g_view.apkPath.empty()) return;
    const std::string appDir = getExeDir(), serial = device->serial, model = device->model, apk = g_view.apkPath;
    const std::string package = androidPackageName(g_view.header.gameId, g_exportedTarget);
    startLogSection(LogCategory::BuildApk, "INSTALACION EN DISPOSITIVO (ADB)");
    g_adbTask.start(launch ? "Instalando y abriendo el juego" : "Instalando el APK", [=](TaskProgress& progress) -> TaskRunner::Done {
        auto logs = std::make_shared<StringList>();
        const std::string adb = findAdbExe(appDir);
        const bool installed = !adb.empty() && adbInstallApk(adb, serial, apk, *logs, &progress);
        const bool opened = installed && launch && adbLaunchApp(adb, serial, package, *logs);
        const bool cancelled = !installed && progress.cancelled();
        return [=]() {
            appendLogsBatch(*logs, LogCategory::BuildApk);
            const std::string where = model + " (" + serial + ")";
            if (!installed)
                setNotice(Notice::Error, cancelled ? "Instalación cancelada" : "No se pudo instalar el APK", where + ". " + firstError(*logs));
            else if (launch && !opened)
                setNotice(Notice::Warning, "APK instalado, pero no se pudo abrir", where + ". " + firstError(*logs));
            else
                setNotice(Notice::Success, launch ? "APK instalado y abierto" : "APK instalado", where);
        };
    }, [](const std::string& reason) { setNotice(Notice::Error, "Error de ADB", reason); });
}

static void startToolCheck()
{
    const std::filesystem::path appDir = getExeDir();
    const ToolTarget toolTarget = g_target == ExportTarget::Windows ? ToolTarget::Windows : g_target == ExportTarget::Quest ? ToolTarget::Quest : ToolTarget::Android;
    g_toolTask.start("Comprobando herramientas", [appDir, toolTarget](TaskProgress&) -> TaskRunner::Done {
        auto tools = std::make_shared<std::vector<ToolStatus>>(checkToolchain(appDir, toolTarget));
        return [tools]() {
            g_tools = *tools;
            for (const ToolStatus& t : g_tools)
                if (!t.ok) appendLog("Herramienta no disponible: " + t.name + ". " + t.detail + ". " + t.help);
        };
    }, [](const std::string& reason) { appendLog("ERROR al comprobar las herramientas: " + reason, LogCategory::ErrorMsg); });
}

// ---- Paneles ----------------------------------------------------------------------------------
static bool colorButton(N64Button kind, const char* label, float height)
{
    pushN64Button(kind);
    const bool pressed = ImGui::Button(label, ImVec2(-1, height));
    ImGui::PopStyleColor(3);
    return pressed;
}

// Panel izquierdo: los pasos en orden, la firma, las opciones avanzadas y las herramientas
static void drawActionsPanel(HWND hwnd)
{
    const bool busy = g_task.busy();
    ImGui::BeginDisabled(busy);
    ImGui::TextColored(N64_YELLOW, "%s", T("PASOS"));
    ImGui::Separator();
    if (colorButton(N64Button::Blue, L("1. Seleccionar ROM (.z64 / .n64 / .v64)").c_str(), 34))
    {
        const std::string filter = std::string("N64 ROMs (*.z64;*.n64;*.v64)|*.z64;*.n64;*.v64|") + T("Todos los archivos") + " (*.*)|*.*|";
        const std::string path = openFileDialog(hwnd, filter.c_str(), T("Seleccionar ROM de Nintendo 64"));
        if (!path.empty()) startRomAnalysis(path);
    }
    if (g_romPath.empty()) ImGui::TextDisabled("%s", T("Ninguna ROM seleccionada"));
    else
    {
        ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyle().Colors[ImGuiCol_TextDisabled]);
        ImGui::TextWrapped("%s", std::filesystem::path(g_romPath).filename().string().c_str());
        ImGui::PopStyleColor();
        ImGui::SetItemTooltip("%s", g_romPath.c_str());
    }
    ImGui::Spacing();
    ImGui::TextWrapped("%s", T("2. Mods (opcional): márcalos en la pestaña Resumen."));
    if (colorButton(N64Button::Blue, "Abrir Mod&TextFinder", 30))
    {
        const std::filesystem::path exeDir = getExeDir();
        const std::filesystem::path candidates[] = {
            exeDir / "ModFinder" / "Mod&TextFinder.exe",
            exeDir.parent_path() / "ModFinder" / "Mod&TextFinder.exe",
            exeDir.parent_path().parent_path() / "ModFinder" / "Mod&TextFinder.exe"
        };
        std::filesystem::path found;
        std::error_code ec;
        for (const auto& p : candidates) { if (std::filesystem::exists(p, ec)) { found = p; break; } }
        if (!found.empty())
            ShellExecuteW(hwnd, L"open", found.wstring().c_str(), nullptr, found.parent_path().wstring().c_str(), SW_SHOWNORMAL);
        else
            setNotice(Notice::Warning, "No se encontro Mod&TextFinder.exe", "Verifica que este en la carpeta ModFinder\\.");
    }
    ImGui::Spacing();
    ImGui::BeginDisabled(!g_view.loaded);
    if (colorButton(N64Button::Green, L("3. Recompilar ROM a Código C").c_str(), 34)) startRecompile();
    ImGui::EndDisabled();
    ImGui::BeginDisabled(g_recompDir.empty());
    {   // para quien se exporta: telefono / tablet o visor Meta Quest
        ImGui::AlignTextToFramePadding();
        ImGui::TextDisabled("%s", T("Destino del port:"));
        ImGui::SameLine();
        ImGui::SetNextItemWidth(-1);
        const std::string names[3] = { T("Android (Teléfono / Tablet)"), T("Meta Quest 2 / 3 (OpenXR)"), T("Windows (.exe)") };
        static const ExportTarget kTargets[3] = { ExportTarget::Android, ExportTarget::Quest, ExportTarget::Windows };
        static const char* const kTargetKeys[3] = { "android", "quest", "windows" };
        const int current = g_target == ExportTarget::Windows ? 2 : g_target == ExportTarget::Quest ? 1 : 0;
        if (ImGui::BeginCombo("##destino", names[current].c_str()))
        {
            for (int i = 0; i < 3; ++i)
            {
                const ExportTarget option = kTargets[i];
                if (ImGui::Selectable(names[i].c_str(), option == g_target) && option != g_target)
                {
                    g_target = option;
                    if (!writeConfig(std::filesystem::path(getExeDir()) / "studio_config.ini", "destino", kTargetKeys[i]))
                        appendLog("ERROR: No se pudo guardar studio_config.ini", LogCategory::ErrorMsg);
                    g_view.coverage = {};
                    syncExistingArtifacts(true);
                    startToolCheck();
                }
            }
            ImGui::EndCombo();
        }
    }
    ImGui::EndDisabled();
    ImGui::BeginDisabled(g_recompDir.empty());
    if (colorButton(N64Button::Blue, (g_target == ExportTarget::Windows ? L("4. Exportar Proyecto Windows (.exe)") : g_target == ExportTarget::Quest ? L("4. Exportar Proyecto Meta Quest (OpenXR)") : L("4. Exportar Proyecto Android NDK")).c_str(), 34)) startExportAndroid();
    ImGui::EndDisabled();
    ImGui::BeginDisabled(g_androidProjectDir.empty());
    if (colorButton(N64Button::Red, (g_target == ExportTarget::Windows ? L("5. Compilar EXE (MSVC)") : L("5. Compilar APK")).c_str(), 34)) startBuildApk();
    ImGui::EndDisabled();

    if (g_target != ExportTarget::Windows)
    {   // instalar en un telefono, tablet o visor Quest conectado por USB / Wi-Fi
        ImGui::Spacing();
        ImGui::Separator();
        ImGui::Spacing();
        ImGui::AlignTextToFramePadding();
        ImGui::TextDisabled("%s", T("Dispositivo ADB:"));
        ImGui::SameLine();
        const bool busy = g_adbTask.busy();
        ImGui::BeginDisabled(busy);
        pushN64Button(N64Button::Blue);
        const bool refresh = ImGui::Button(L("Refrescar").c_str());
        ImGui::PopStyleColor(3);
        ImGui::EndDisabled();
        if (refresh) startAdbRefresh();
        auto label = [](const AdbDevice& d) {
            std::string text = d.model + "  ·  " + d.serial;
            if (d.unauthorized()) text += std::string("  ") + T("(acepta la depuración USB en el dispositivo)");
            else if (!d.ready()) text += "  (" + d.state + ")";
            return text;
        };
        const AdbDevice* current = selectedAdbDevice();
        const std::string preview = current ? label(*current) : std::string(T(g_adbProblem.empty() ? "Sin dispositivos conectados" : g_adbProblem.c_str()));
        ImGui::SetNextItemWidth(-1);
        if (ImGui::BeginCombo("##adb", preview.c_str()))
        {
            for (const AdbDevice& d : g_adbDevices)
                if (ImGui::Selectable((label(d) + "##" + d.serial).c_str(), d.serial == g_adbSelected)) g_adbSelected = d.serial;
            ImGui::EndCombo();
        }
        if (current && current->unauthorized())
            ImGui::TextColored(ImVec4(1.0f, 0.78f, 0.35f, 1.0f), "%s", T("Acepta el aviso de depuración USB en la pantalla del dispositivo y pulsa Refrescar."));
        std::error_code ec;
        const bool hasApk = g_exportedTarget == g_target && g_view.apkPath.size() > 4 &&
                            g_view.apkPath.compare(g_view.apkPath.size() - 4, 4, ".apk") == 0 && std::filesystem::exists(g_view.apkPath, ec);
        const bool canInstall = hasApk && current && current->ready() && !busy;
        ImGui::BeginDisabled(!canInstall);
        if (colorButton(N64Button::Green, L("Instalar APK").c_str(), 30)) startAdbInstall(false);
        if (colorButton(N64Button::Green, L("Instalar y Abrir").c_str(), 30)) startAdbInstall(true);
        ImGui::EndDisabled();
        if (busy) ImGui::TextDisabled("%s  (%d s)", T(g_adbTask.title()), g_adbTask.seconds());
        else if (!hasApk) ImGui::TextDisabled("%s", T("Compila el APK para poder instalarlo."));
    }

    ImGui::Spacing();
    if (g_target != ExportTarget::Windows && ImGui::CollapsingHeader(L("Firma del APK (opcional)").c_str()))
    {
        ImGui::TextWrapped("%s", T("Sin keystore y contraseña el APK se firma en modo Debug."));
        ImGui::Text("%s", T("Ruta del keystore (.jks):"));
        pushN64Button(N64Button::Blue);
        const bool browseKeystore = ImGui::Button(L("Explorar").c_str());
        ImGui::PopStyleColor(3);
        if (browseKeystore)
        {
            const std::string filter = std::string("Keystore (*.jks;*.keystore)|*.jks;*.keystore|") + T("Todos") + " (*.*)|*.*|";
            const std::string ks = openFileDialog(hwnd, filter.c_str(), T("Seleccionar Keystore"));
            if (!ks.empty()) strncpy_s(g_keystoreBuf, ks.c_str(), sizeof(g_keystoreBuf) - 1);
        }
        ImGui::SameLine();
        ImGui::SetNextItemWidth(-1);
        ImGui::InputText("##KeystorePath", g_keystoreBuf, sizeof(g_keystoreBuf));
        ImGui::Text("%s", T("Alias de clave:"));
        ImGui::SetNextItemWidth(-1);
        ImGui::InputText("##KeyAlias", g_keyAliasBuf, sizeof(g_keyAliasBuf));
        ImGui::Text("%s", T("Contraseña del keystore:"));
        ImGui::SetNextItemWidth(-1);
        ImGui::InputText("##StorePass", g_storePassBuf, sizeof(g_storePassBuf), ImGuiInputTextFlags_Password);
        ImGui::Text("%s", T("Contraseña de la clave:"));
        ImGui::SetNextItemWidth(-1);
        ImGui::InputText("##KeyPass", g_keyPassBuf, sizeof(g_keyPassBuf), ImGuiInputTextFlags_Password);
    }
    if (ImGui::CollapsingHeader(L("Opciones avanzadas").c_str()))
    {
        ImGui::BeginDisabled(!g_view.loaded);
        if (colorButton(N64Button::Green, L("Re-escanear Funciones MIPS").c_str(), 28)) startRomAnalysis(g_loadedPath, g_view.applied);
        if (colorButton(N64Button::Blue, L("Exportar Mapa de Símbolos (.TOML)").c_str(), 28))
        {
            const std::string defName = sanitizeId(g_view.header.gameId) + "_symbols.toml";
            const std::string savePath = saveFileDialog(hwnd, "TOML (.toml)\0*.toml\0", "toml", defName.c_str());
            if (!savePath.empty()) startExportSymbols(savePath);
        }
        ImGui::EndDisabled();
    }
    ImGui::EndDisabled();

    ImGui::Spacing();
    ImGui::TextColored(N64_YELLOW, "%s", T("HERRAMIENTAS"));
    ImGui::Separator();
    drawToolList(g_tools, g_toolTask.busy());
    ImGui::BeginDisabled(g_toolTask.busy());
    if (ImGui::Button(L("Volver a comprobar").c_str(), ImVec2(-1, 0))) startToolCheck();
    ImGui::EndDisabled();
}

static void drawFunctionsTable()
{
    if (!g_analyzer)
    {
        ImGui::TextDisabled("%s", T("Carga una ROM para ver sus funciones."));
        return;
    }
    ImGui::TextColored(N64_YELLOW, "%s", T("FUNCIONES MIPS DETECTADAS (" + std::to_string(g_analyzer->getTotalFunctions()) + ")"));
    ImGui::Separator();
    if (ImGui::BeginTable("FuncsTable", 3,
        ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY | ImGuiTableFlags_Resizable))
    {
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableSetupColumn(L("Direccion VRAM").c_str(), ImGuiTableColumnFlags_WidthFixed, 140.0f);
        ImGui::TableSetupColumn(L("Nombre de Funcion").c_str(), ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableSetupColumn(L("Tamano (Bytes)").c_str(), ImGuiTableColumnFlags_WidthFixed, 130.0f);
        ImGui::TableHeadersRow();
        const auto& funcs = g_analyzer->getFunctions();
        ImGuiListClipper clipper;
        clipper.Begin(static_cast<int>(funcs.size()));
        while (clipper.Step())
        {
            for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; row++)
            {
                const auto& f = funcs[row];
                ImGui::TableNextRow();
                ImGui::TableSetColumnIndex(0);
                ImGui::TextColored(ImVec4(0.30f, 0.80f, 1.0f, 1.0f), "0x%08X", f.vramAddress);
                ImGui::TableSetColumnIndex(1);
                ImGui::TextUnformatted(f.name.c_str());
                ImGui::TableSetColumnIndex(2);
                ImGui::Text("%u", f.size);
            }
        }
        ImGui::EndTable();
    }
}

// Selector de idioma en la esquina superior derecha. La eleccion se guarda en studio_config.ini
static void drawLanguageSelector(float top)
{
    static const char* const names[2] = { "Español", "English" };
    const ImGuiStyle& style = ImGui::GetStyle();
    const float width = ImGui::CalcTextSize(names[0]).x + ImGui::CalcTextSize(names[1]).x + style.FramePadding.x * 4.0f + style.ItemSpacing.x;
    ImGui::SameLine(ImGui::GetWindowWidth() - width - style.WindowPadding.x);
    for (int i = 0; i < 2; ++i)
    {
        if (i) ImGui::SameLine();
        ImGui::SetCursorPosY(top - style.FramePadding.y);  // SameLine vuelve a la altura del titulo
        const Language language = i ? Language::English : Language::Spanish;
        const bool active = currentLanguage() == language;
        if (active) pushN64Button(N64Button::Blue);
        const bool pressed = ImGui::Button(names[i]);
        if (active) ImGui::PopStyleColor(3);
        if (pressed && !active)
        {
            setLanguage(language);
            if (!saveLanguage(std::filesystem::path(getExeDir()) / "studio_config.ini"))
                appendLog("ERROR: No se pudo guardar studio_config.ini", LogCategory::ErrorMsg);
        }
    }
}

// El registro completo, con los mensajes tecnicos de cada etapa
static void drawConsole(HWND hwnd)
{
    ImGui::AlignTextToFramePadding();
    ImGui::TextColored(N64_YELLOW, "%s", T("CONSOLA DE SALIDA"));
    ImGui::SameLine();
    if (ImGui::Button(L("Copiar Ultima Etapa").c_str())) copyLogsToClipboard(hwnd, true);
    ImGui::SameLine();
    if (ImGui::Button(L("Copiar Todo").c_str())) copyLogsToClipboard(hwnd, false);
    ImGui::SameLine();
    if (ImGui::Button(L("Limpiar").c_str()))
    {
        std::lock_guard<std::mutex> lock(g_logsMutex);
        g_logs.clear();
        g_lastSectionStart = 0;
    }
    ImGui::Separator();
    ImGui::BeginChild("ConsoleScrollRegion", ImVec2(0, 0), false, ImGuiWindowFlags_HorizontalScrollbar);
    {
        std::lock_guard<std::mutex> lock(g_logsMutex);
        if (g_logs.empty()) ImGui::TextDisabled("%s", T("Listo."));
        ImGuiListClipper clipper;
        clipper.Begin(static_cast<int>(g_logs.size()));
        while (clipper.Step())
        {
            for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i)
            {
                const LogEntry& entry = g_logs[i];
                ImGui::TextColored(getCategoryColor(entry.cat, entry.text), "%s", entry.text.c_str());
            }
        }
        if (g_scrollToBottom)
        {
            ImGui::SetScrollHereY(1.0f);
            g_scrollToBottom = false;
        }
    }
    ImGui::EndChild();
}

// Panel derecho: resumen del juego, tabla de funciones y registro tecnico
static void drawViews(HWND hwnd)
{
    if (!ImGui::BeginTabBar("Views")) return;
    if (ImGui::BeginTabItem(L("  Resumen  ").c_str()))
    {
        ImGui::BeginChild("SummaryView", ImVec2(0, 0));
        if (!g_view.loaded)
        {
            if (drawNotice(g_view.notice)) g_showLogTab = true;
            drawStartPanel();
        }
        else
        {
            switch (drawSummary(g_view, g_task.busy()))
            {
                case SummaryAction::ApplyPatches: startApplyPatches(); break;
                case SummaryAction::RestoreRom: startRomAnalysis(g_romPath); break;
                case SummaryAction::ShowLog: g_showLogTab = true; break;
                case SummaryAction::OpenApkFolder:
                    ShellExecuteA(hwnd, "open", std::filesystem::path(g_view.apkPath).parent_path().string().c_str(),
                                  nullptr, nullptr, SW_SHOWNORMAL);
                    break;
                case SummaryAction::None: break;
            }
        }
        ImGui::EndChild();
        ImGui::EndTabItem();
    }
    if (ImGui::BeginTabItem(L("  Funciones MIPS  ").c_str()))
    {
        drawFunctionsTable();
        ImGui::EndTabItem();
    }
    const ImGuiTabItemFlags logFlags = g_showLogTab ? ImGuiTabItemFlags_SetSelected : 0;
    g_showLogTab = false;
    if (ImGui::BeginTabItem(L("  Registro técnico  ").c_str(), nullptr, logFlags))
    {
        drawConsole(hwnd);
        ImGui::EndTabItem();
    }
    ImGui::EndTabBar();
}

int WINAPI WinMain(HINSTANCE hInstance, HINSTANCE, LPSTR, int)
{
WNDCLASSEXW wc = {
sizeof(wc), CS_CLASSDC, WndProc, 0L, 0L,
hInstance, nullptr, nullptr, nullptr, nullptr,
L"N64RecompStudioWnd", nullptr
};
wc.hIcon = loadAppIcon(hInstance, true);
wc.hIconSm = loadAppIcon(hInstance, false);
RegisterClassExW(&wc);
HWND hwnd = CreateWindowW(
wc.lpszClassName,
L"N64RecompStudio - MIPS Static Recompiler",
WS_OVERLAPPEDWINDOW,
100, 100, 1360, 820,
nullptr, nullptr, wc.hInstance, nullptr);
if (!CreateDeviceD3D(hwnd))
{
    CleanupDeviceD3D();
    UnregisterClassW(wc.lpszClassName, wc.hInstance);
    return 1;
}
g_mainHwnd = hwnd;
SendMessageW(hwnd, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(wc.hIcon));
SendMessageW(hwnd, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(wc.hIconSm));
ShowWindow(hwnd, SW_SHOWDEFAULT);
UpdateWindow(hwnd);
IMGUI_CHECKVERSION();
ImGui::CreateContext();
ImGuiIO & io = ImGui::GetIO();
io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
io.ConfigErrorRecovery = true;
io.ConfigErrorRecoveryEnableAssert = false;
io.ConfigErrorRecoveryEnableTooltip = false;
applyN64Theme();
loadLanguage(std::filesystem::path(getExeDir()) / "studio_config.ini");
{
    const std::string saved = readConfig(std::filesystem::path(getExeDir()) / "studio_config.ini", "destino");
    g_target = saved == "windows" ? ExportTarget::Windows : saved == "quest" ? ExportTarget::Quest : ExportTarget::Android;
}
ImGui_ImplWin32_Init(hwnd);
ImGui_ImplDX11_Init(g_pd3dDevice, g_pd3dDeviceContext);
if (!loadStudioLogo(g_pd3dDevice, g_logo))
    appendLog("Aviso: no se pudo cargar el logo incrustado.");
startToolCheck();
bool done = false;
while (!done)
{
    MSG msg;
    while (PeekMessage(&msg, nullptr, 0U, 0U, PM_REMOVE))
    {
        TranslateMessage(&msg);
        DispatchMessage(&msg);
        if (msg.message == WM_QUIT)
            done = true;
    }
    if (done)
        break;
    // Fuera del fotograma: las continuaciones pueden sustituir la textura del logo del juego
    g_task.poll();
    g_toolTask.poll();
    g_adbTask.poll();
    if (g_target != ExportTarget::Windows && !g_adbTask.busy() &&
        (g_adbFirstRefresh || std::chrono::steady_clock::now() - g_adbLastRefresh > std::chrono::seconds(5)))
    {
        g_adbFirstRefresh = false;
        startAdbRefresh();  // detecta al conectar o desconectar sin pulsar nada
    }
    if (g_closeRequested && !g_task.busy())
        break;
    if (IsIconic(hwnd))
    {
        Sleep(100);  // minimizada no hay nada que dibujar y Present no frena el bucle
        continue;
    }
    if (g_ResizeWidth != 0 && g_ResizeHeight != 0)
    {
        CleanupRenderTarget();
        g_pSwapChain->ResizeBuffers(0, g_ResizeWidth, g_ResizeHeight, DXGI_FORMAT_UNKNOWN, 0);
        g_ResizeWidth = g_ResizeHeight = 0;
        CreateRenderTarget();
    }
    ImGui_ImplDX11_NewFrame();
    ImGui_ImplWin32_NewFrame();
    ImGui::NewFrame();
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(viewport->WorkPos);
    ImGui::SetNextWindowSize(viewport->WorkSize);
    ImGuiWindowFlags hostFlags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoCollapse |
    ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
    ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoNavFocus;
    ImGui::Begin("MainHost", nullptr, hostFlags);
    float titleTop = ImGui::GetCursorPosY();
    if (g_logo.emblem)
    {
        const float side = 36.0f;
        titleTop += (side - ImGui::GetTextLineHeight()) * 0.5f;
        ImGui::Image((ImTextureID)(intptr_t)g_logo.emblem, ImVec2(side, side));
        ImGui::SameLine();
        ImGui::SetCursorPosY(titleTop);
    }
    ImGui::TextColored(ImVec4(0.25f, 0.75f, 1.0f, 1.0f), "N64RecompStudio");
    ImGui::SameLine();
    ImGui::SetCursorPosY(titleTop);
    ImGui::TextDisabled("| MIPS Static Recompiler & Port Builder");
    drawLanguageSelector(titleTop);
    ImGui::Separator();
    if (drawPipeline(g_view, g_task))
    {
        g_task.cancel();
        appendLog("Cancelacion solicitada.");
    }
    if (drawToolWarning(g_tools, g_toolTask.busy())) startToolCheck();
    // El ancho del panel izquierdo se puede arrastrar por su borde
    ImGui::BeginChild("LeftPanel", ImVec2(360.0f, 0), ImGuiChildFlags_Borders | ImGuiChildFlags_ResizeX);
    drawActionsPanel(hwnd);
    ImGui::EndChild();
    ImGui::SameLine();
    ImGui::BeginChild("RightPanel", ImVec2(0, 0), ImGuiChildFlags_Borders);
    drawViews(hwnd);
    ImGui::EndChild();
    ImGui::End();
    ImGui::Render();
    const float clear_color[4] = { N64_CONSOLE.x, N64_CONSOLE.y, N64_CONSOLE.z, 1.0f };
    g_pd3dDeviceContext->OMSetRenderTargets(1, &g_mainRenderTargetView, nullptr);
    g_pd3dDeviceContext->ClearRenderTargetView(g_mainRenderTargetView, clear_color);
    ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
    g_pSwapChain->Present(1, 0);
}
if (g_view.gameLogo) { g_view.gameLogo->Release(); g_view.gameLogo = nullptr; }
releaseStudioLogo(g_logo);
ImGui_ImplDX11_Shutdown();
ImGui_ImplWin32_Shutdown();
ImGui::DestroyContext();
CleanupDeviceD3D();
DestroyWindow(hwnd);
UnregisterClassW(wc.lpszClassName, wc.hInstance);
return 0;
}
int main() { return WinMain(GetModuleHandle(nullptr), nullptr, GetCommandLineA(), SW_SHOWDEFAULT); }







