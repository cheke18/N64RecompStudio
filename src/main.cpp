#define NOMINMAX
#include <windows.h>
#include <commdlg.h>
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

#include "imgui.h"
#include "imgui_impl_win32.h"
#include "imgui_impl_dx11.h"

#include "RomAnalyzer.h"
#include "RecompilerEngine.h"
#include "AndroidExporter.h"
#include "StudioLogo.h"
#include "RomPatcher.h"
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

static RomAnalyzer g_analyzer;
static bool g_romLoaded = false;
static std::string g_romPath;
static std::string g_recompDir;
static std::string g_androidProjectDir;

static char g_keystoreBuf[512] = "E:/Programs/N64AndroidEmulator/keystore/keystore.jks";
static char g_keyAliasBuf[128] = "key0";
static char g_storePassBuf[128] = "";
static char g_keyPassBuf[128] = "";

// Parches de mods/<GAMEID>/ para la ROM cargada, cuales estan marcados y cuales se aplicaron a su copia
static std::vector<ModPatch> g_modPatches;
static std::vector<char> g_modSelected;
static std::vector<std::string> g_appliedPatches;

static std::atomic<bool> g_isBusy { false };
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

// Blue: elegir y exportar. Green: analizar y recompilar. Red: compilar el APK (o el EXE)
enum class N64Button { Blue, Green, Red };

// Pareja de PopStyleColor(3)
static void pushN64Button(N64Button kind)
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
    const char* hint = "Selecciona una ROM de Nintendo 64 para empezar";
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

static void scanMods()
{
    const std::filesystem::path root = findModsRoot(getExeDir());
    const std::string gameId = sanitizeId(g_analyzer.getHeader().gameId);
    g_modPatches = scanModPatches(root, gameId);
    g_modSelected.assign(g_modPatches.size(), 0);
    if (!g_modPatches.empty())
        appendLog("Mods: " + std::to_string(g_modPatches.size()) + " parches en mods/" + gameId + "/ (Traducciones y Hacks).", LogCategory::RomLoad);
}

// Carga la ROM elegida (o su copia parcheada) y deja el resto del proceso como recien cargada
static bool analyzeRom(const std::string& path)
{
    g_romLoaded = g_analyzer.loadRom(path);
    g_recompDir.clear();
    g_androidProjectDir.clear();
    if (g_romLoaded)
    {
        appendLog("Cabecera leida: " + g_analyzer.getHeader().title, LogCategory::RomLoad);
        appendLog("Escaneo automatico completado: " + std::to_string(g_analyzer.getTotalFunctions()) + " funciones MIPS.", LogCategory::RomLoad);
    }
    return g_romLoaded;
}

// Aplica los parches marcados, en el orden de la lista, a una copia de la ROM y la analiza. La original no se toca
static void applySelectedPatches()
{
    startLogSection(LogCategory::RomLoad, "APLICAR MODS A UNA COPIA DE LA ROM");
    std::ifstream in(g_romPath, std::ios::binary);
    std::vector<uint8_t> rom((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    if (rom.size() < 0x1000) { appendLog("ERROR: no se pudo leer la ROM original.", LogCategory::ErrorMsg); return; }
    RomAnalyzer converter;
    converter.normalizeToBigEndian(rom);
    std::vector<std::string> applied;
    for (size_t i = 0; i < g_modPatches.size(); ++i)
    {
        if (!g_modSelected[i]) continue;
        const ModPatch& mod = g_modPatches[i];
        const std::string name = mod.mod + " / " + mod.file;
        std::ifstream patchFile(mod.path, std::ios::binary);
        const std::vector<uint8_t> patch((std::istreambuf_iterator<char>(patchFile)), std::istreambuf_iterator<char>());
        std::vector<uint8_t> out;
        std::string notes, error;
        if (patch.empty() || !applyRomPatch(rom, patch, out, notes, error))
        {
            appendLog("ERROR en " + name + ": " + (patch.empty() ? "no se pudo leer el parche" : error), LogCategory::ErrorMsg);
            appendLog("No se ha cambiado nada: sigue cargada la ROM anterior.", LogCategory::ErrorMsg);
            return;
        }
        rom.swap(out);
        applied.push_back(name);
        appendLog("Aplicado: " + name + (notes.empty() ? "" : " (" + notes + ")"), LogCategory::RomLoad);
    }
    if (applied.empty()) return;
    const std::filesystem::path folder = std::filesystem::path(getExeDir()) / "mod_rom";
    std::error_code ec;
    std::filesystem::create_directories(folder, ec);
    const std::filesystem::path copy = folder / (sanitizeId(g_analyzer.getHeader().gameId) + "_mods.z64");
    std::ofstream out(copy, std::ios::binary | std::ios::trunc);
    out.write(reinterpret_cast<const char*>(rom.data()), static_cast<std::streamsize>(rom.size()));
    out.close();
    if (!out) { appendLog("ERROR: no se pudo escribir la copia parcheada en " + copy.string(), LogCategory::ErrorMsg); return; }
    appendLog("Copia temporal: " + copy.string(), LogCategory::RomLoad);
    if (analyzeRom(copy.string())) g_appliedPatches = applied;
    else
    {
        appendLog("ERROR: la ROM parcheada no se reconoce; se vuelve a la original.", LogCategory::ErrorMsg);
        g_appliedPatches.clear();
        analyzeRom(g_romPath);
    }
}

static void workerRecompile(std::string outDir)
{
    StringList localLogs;
    bool ok = RecompilerEngine::recompileRom(g_analyzer, outDir, localLogs);
    appendLogsBatch(localLogs, LogCategory::RecompileC);
    if (ok)
    {
        g_recompDir = outDir;
        appendLog("Recompilacion completada exitosamente.", LogCategory::RecompileC);
    }
    else
    {
        appendLog("ERROR: Fallo la recompilacion a codigo C.", LogCategory::ErrorMsg);
    }
    g_isBusy = false;
}

static void workerExportAndroid(std::string tplDir, std::string recompSrc, std::string androidOut, RomHeader hdr)
{
    StringList localLogs;
    bool ok = exportAndroidProject(tplDir, recompSrc, androidOut, hdr, localLogs);
    appendLogsBatch(localLogs, LogCategory::ExportAndroid);
    if (ok)
    {
        g_androidProjectDir = androidOut;
    }
    g_isBusy = false;
}

static void workerBuildApk(std::string projDir, std::string outApk, std::string ksPath,
std::string alias, std::string storePass, std::string keyPass)
{
    StringList localLogs;
    bool ok = buildAndroidApk(projDir, outApk, ksPath, alias, storePass, keyPass, localLogs);
    appendLogsBatch(localLogs, LogCategory::BuildApk);
    if (!ok)
    {
        appendLog("ERROR al compilar el APK.", LogCategory::ErrorMsg);
    }
    g_isBusy = false;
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
ImGui_ImplWin32_Init(hwnd);
ImGui_ImplDX11_Init(g_pd3dDevice, g_pd3dDeviceContext);
if (!loadStudioLogo(g_pd3dDevice, g_logo))
    appendLog("Aviso: no se pudo cargar el logo incrustado.");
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
    ImGui::Separator();
    static float leftWidth = 480.0f;
        static float consoleHeight = 260.0f;
        float availW = ImGui::GetContentRegionAvail().x;
        if (leftWidth < 280.0f) leftWidth = 280.0f;
        if (leftWidth > availW - 320.0f) leftWidth = std::max(280.0f, availW - 320.0f);
    bool busy = g_isBusy.load();
    // PANEL IZQUIERDO
    ImGui::BeginChild("LeftPanel", ImVec2(leftWidth, 0), true);
    ImGui::BeginDisabled(busy);
    pushN64Button(N64Button::Blue);
    if (ImGui::Button("Seleccionar ROM (.z64 / .n64 / .v64)", ImVec2(-1, 32)))
    {
        std::string path = openFileDialog(
        hwnd,
        "N64 ROMs (*.z64;*.n64;*.v64)|*.z64;*.n64;*.v64|Todos los archivos (*.*)|*.*|",
        "Seleccionar ROM de Nintendo 64");
        if (!path.empty())
        {
            startLogSection(LogCategory::RomLoad, "CARGA Y ANALISIS DE ROM");
            g_romPath = path;
            g_lastSectionStart = g_logs.size(); appendLog("=== [ETAPA 1: CARGA ROM] ==="); appendLog("Archivo seleccionado: " + g_romPath, LogCategory::RomLoad);
            g_appliedPatches.clear();
            if (analyzeRom(g_romPath)) scanMods();
            else
            {
                g_modPatches.clear();
                g_modSelected.clear();
                appendLog("ERROR: No se pudo cargar o reconocer la ROM.", LogCategory::ErrorMsg);
            }
        }
    }
    ImGui::PopStyleColor(3);
    ImGui::TextWrapped("Ruta: %s", g_romPath.empty() ? "(Ninguna)" : g_romPath.c_str());
    ImGui::Spacing();
    ImGui::TextColored(N64_YELLOW, "INFORMACION DEL CARTUCHO");
    ImGui::Separator();
    if (g_romLoaded)
    {
        const auto&h = g_analyzer.getHeader();
        ImGui::Text("Titulo:   %s", h.title.c_str());
        ImGui::Text("Game ID:  %s", h.gameId.c_str());
        ImGui::Text("Formato:  %s", h.format.c_str());
        ImGui::Text("Tamano:   %.2f MB (%llu bytes)", (double)h.size / (1024.0 * 1024.0), (unsigned long long)h.size);
        ImGui::Text("CRC1:     0x%08X", h.crc1);
        ImGui::Text("CRC2:     0x%08X", h.crc2);
    }
    else
    {
        ImGui::TextDisabled("Carga una ROM para ver sus metadatos.");
    }
    if (g_romLoaded)
    {
        ImGui::Spacing();
        ImGui::TextColored(N64_YELLOW, "MODS (TRADUCCIONES Y HACKS)");
        ImGui::Separator();
        if (g_modPatches.empty())
            ImGui::TextWrapped("No hay parches para %s en mods/<GAMEID>/Traducciones ni Hacks.", sanitizeId(g_analyzer.getHeader().gameId).c_str());
        else
        {
            const float rows = static_cast<float>((std::min)(g_modPatches.size(), static_cast<size_t>(6)));
            ImGui::BeginChild("ModList", ImVec2(0, rows * ImGui::GetFrameHeightWithSpacing() + 18.0f), true, ImGuiWindowFlags_HorizontalScrollbar);
            for (size_t i = 0; i < g_modPatches.size(); ++i)
            {
                const ModPatch& mod = g_modPatches[i];
                std::string label = std::string(mod.type == "Traducciones" ? "[Trad] " : "[Hack] ") + mod.mod + " / " + mod.file;
                if (!mod.language.empty()) label += " (" + mod.language + ")";
                label += "##mod" + std::to_string(i);
                bool selected = g_modSelected[i] != 0;
                if (ImGui::Checkbox(label.c_str(), &selected)) g_modSelected[i] = selected ? 1 : 0;
            }
            ImGui::EndChild();
            const bool any = std::find(g_modSelected.begin(), g_modSelected.end(), 1) != g_modSelected.end();
            ImGui::BeginDisabled(!any);
            pushN64Button(N64Button::Green);
            const bool apply = ImGui::Button("Aplicar parches marcados y analizar", ImVec2(-1, 30));
            ImGui::PopStyleColor(3);
            ImGui::EndDisabled();
            if (apply) applySelectedPatches();
            if (!g_appliedPatches.empty())
            {
                ImGui::TextWrapped("Se esta usando una copia parcheada (%d):", static_cast<int>(g_appliedPatches.size()));
                for (const std::string& name : g_appliedPatches) ImGui::BulletText("%s", name.c_str());
                pushN64Button(N64Button::Blue);
                const bool restore = ImGui::Button("Volver a la ROM original", ImVec2(-1, 28));
                ImGui::PopStyleColor(3);
                if (restore)
                {
                    startLogSection(LogCategory::RomLoad, "ROM ORIGINAL");
                    g_appliedPatches.clear();
                    analyzeRom(g_romPath);
                }
            }
        }
    }
    ImGui::Spacing();
    ImGui::TextColored(N64_YELLOW, "ANALISIS Y RECOMPILACION");
    ImGui::Separator();
    ImGui::BeginDisabled(!g_romLoaded);
    pushN64Button(N64Button::Green);
    const bool rescan = ImGui::Button("Re-escanear Funciones MIPS", ImVec2(-1, 28));
    ImGui::PopStyleColor(3);
    if (rescan)
    {
        startLogSection(LogCategory::RomLoad, "RE-ESCANEO DE FUNCIONES MIPS");
        const auto&data = g_analyzer.getRomData();
        if (g_analyzer.scanFunctions(data.data(), data.size()))
        {
            appendLog("Re-escaneo completado: " +
            std::to_string(g_analyzer.getTotalFunctions()) + " funciones.", LogCategory::RomLoad);
        }
    }
    pushN64Button(N64Button::Blue);
    const bool exportSymbols = ImGui::Button("Exportar Mapa de Simbolos (.TOML)", ImVec2(-1, 28));
    ImGui::PopStyleColor(3);
    if (exportSymbols)
    {
        std::string defName = sanitizeId(g_analyzer.getHeader().gameId) + "_symbols.toml";
        std::string savePath = saveFileDialog(hwnd, "TOML (.toml)\0.toml\0", "toml", defName.c_str());
        if (!savePath.empty())
        {
            startLogSection(LogCategory::RomLoad, "EXPORTACION DE SIMBOLOS .TOML");
            if (g_analyzer.exportToml(savePath))
                appendLog("Mapa de simbolos exportado a: " + savePath, LogCategory::RomLoad);
            else
                appendLog("ERROR: No se pudo exportar el archivo .toml", LogCategory::ErrorMsg);
        }
    }
    pushN64Button(N64Button::Green);
    if (ImGui::Button("Recompilar ROM a Codigo C", ImVec2(-1, 30)))
    {
        startLogSection(LogCategory::RecompileC, "RECOMPILACION A CODIGO C");
        std::string gameFolder = sanitizeId(g_analyzer.getHeader().gameId);
        std::string outDir = (std::filesystem::path(getExeDir()) / "recomp_out" / gameFolder).string();
        g_isBusy = true;
        g_lastSectionStart = g_logs.size(); appendLog("=== [ETAPA 2: RECOMPILAR A C] ==="); appendLog("Iniciando recompilacion en: " + outDir, LogCategory::RecompileC);
        std::thread(workerRecompile, outDir).detach();
    }
    ImGui::PopStyleColor(3);
    ImGui::BeginDisabled(g_recompDir.empty());
    pushN64Button(N64Button::Blue);
    if (ImGui::Button("Exportar Proyecto Android NDK", ImVec2(-1, 30)))
    {
        startLogSection(LogCategory::ExportAndroid, "EXPORTACION DE PROYECTO ANDROID NDK");
        g_lastSectionStart = g_logs.size(); appendLog("=== [ETAPA 3: EXPORTAR ANDROID] ==="); std::string exeDir = getExeDir();
        std::filesystem::path tplCandidate = std::filesystem::path(exeDir) / "templates" / "android_ndk";
        if (!std::filesystem::exists(tplCandidate))
            tplCandidate = std::filesystem::path(exeDir) / "templates" / "android";
        std::string tplDir = tplCandidate.string();
        std::string gameFolder = sanitizeId(g_analyzer.getHeader().gameId);
        std::string androidOut = (std::filesystem::path(exeDir) / "android_projects" / gameFolder).string();
        g_isBusy = true;
        std::thread(workerExportAndroid, tplDir, g_recompDir, androidOut, g_analyzer.getHeader()).detach();
    }
    ImGui::PopStyleColor(3);
    ImGui::EndDisabled();
    ImGui::EndDisabled();
    ImGui::Spacing();
    ImGui::TextColored(N64_YELLOW, "FIRMA DE APK (RELEASE)");
    ImGui::Separator();
    ImGui::TextWrapped("Exporta un proyecto Android y luego usa este boton para compilar el APK (si dejas keystore/password vacios compila en Debug).");
    ImGui::Text("Ruta del keystore (.jks):");
    pushN64Button(N64Button::Blue);
    const bool browseKeystore = ImGui::Button("Explorar");
    ImGui::PopStyleColor(3);
    if (browseKeystore)
    {
        std::string ks = openFileDialog(hwnd, "Keystore (*.jks;*.keystore)|*.jks;*.keystore|Todos (*.*)|*.*|", "Seleccionar Keystore");
        if (!ks.empty())
            strncpy_s(g_keystoreBuf, ks.c_str(), sizeof(g_keystoreBuf) - 1);
    }
    ImGui::SameLine();
    ImGui::SetNextItemWidth(-1);
    ImGui::InputText("##KeystorePath", g_keystoreBuf, sizeof(g_keystoreBuf));
    ImGui::Text("Alias de clave:");
    ImGui::SetNextItemWidth(-1);
    ImGui::InputText("##KeyAlias", g_keyAliasBuf, sizeof(g_keyAliasBuf));
    ImGui::Text("Password del keystore:");
    ImGui::SetNextItemWidth(-1);
    ImGui::InputText("##StorePass", g_storePassBuf, sizeof(g_storePassBuf), ImGuiInputTextFlags_Password);
    ImGui::Text("Password de la clave:");
    ImGui::SetNextItemWidth(-1);
    ImGui::InputText("##KeyPass", g_keyPassBuf, sizeof(g_keyPassBuf), ImGuiInputTextFlags_Password);
    ImGui::Spacing();
    if (!g_androidProjectDir.empty())
        ImGui::TextWrapped("El proyecto Android esta listo en: %s", g_androidProjectDir.c_str());
    ImGui::BeginDisabled(g_androidProjectDir.empty());
    pushN64Button(N64Button::Red);
    if (ImGui::Button("Compilar APK (Release / Debug)", ImVec2(-1, 32)))
    {
        startLogSection(LogCategory::BuildApk, "COMPILACION DE APK (GRADLE)");
        std::string gameFolder = sanitizeId(g_analyzer.getHeader().gameId);
        g_lastSectionStart = g_logs.size(); appendLog("=== [ETAPA 4: COMPILAR APK] ==="); std::string outApk = (std::filesystem::path(getExeDir()) / "apk_out" / (gameFolder + ".apk")).string();
        g_isBusy = true;
        std::thread(
        workerBuildApk,
        g_androidProjectDir,
        outApk,
        std::string(g_keystoreBuf),
        std::string(g_keyAliasBuf),
        std::string(g_storePassBuf),
        std::string(g_keyPassBuf)
        ).detach();
    }
    ImGui::PopStyleColor(3);
    ImGui::EndDisabled();
    ImGui::EndDisabled();
    ImGui::EndChild();
    ImGui::SameLine();
    // PANEL DERECHO
    ImGui::BeginChild("RightPanel", ImVec2(0, 0), false);
    float availH = ImGui::GetContentRegionAvail().y;
if (consoleHeight < 120.0f) consoleHeight = 120.0f;
if (consoleHeight > availH - 140.0f) consoleHeight = std::max(120.0f, availH - 140.0f);
float tableHeight = availH - consoleHeight - 8.0f;
    if (tableHeight < 150.0f) tableHeight = 150.0f;
    ImGui::BeginChild("FunctionsChild", ImVec2(0, tableHeight), true);
    if (!g_romLoaded)
        drawStartPanel();
    else
    {
    ImGui::TextColored(N64_YELLOW,
    "FUNCIONES MIPS DETECTADAS (%llu)",
    static_cast<unsigned long long>(g_analyzer.getTotalFunctions()));
    ImGui::Separator();
    if (ImGui::BeginTable("FuncsTable", 3,
    ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY | ImGuiTableFlags_Resizable))
    {
        ImGui::TableSetupColumn("Direccion VRAM", ImGuiTableColumnFlags_WidthFixed, 140.0f);
        ImGui::TableSetupColumn("Nombre de Funcion", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableSetupColumn("Tamano (Bytes)", ImGuiTableColumnFlags_WidthFixed, 130.0f);
        ImGui::TableHeadersRow();
        const auto&funcs = g_analyzer.getFunctions();
        ImGuiListClipper clipper;
        clipper.Begin(static_cast<int>(funcs.size()));
        while (clipper.Step())
        {
            for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; row++)
            {
                const auto&f = funcs[row];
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
    ImGui::EndChild();
    ImGui::BeginChild("ConsoleChild", ImVec2(0, 0), true);
    ImGui::AlignTextToFramePadding();
    ImGui::TextColored(N64_YELLOW, "CONSOLA DE SALIDA");
    ImGui::SameLine();
    if (ImGui::Button("Copiar Ultima Etapa"))
    {
        copyLogsToClipboard(hwnd, true);
    }
    ImGui::SameLine();
    if (ImGui::Button("Copiar Todo"))
    {
        copyLogsToClipboard(hwnd, false);
    }
    ImGui::SameLine();
    if (ImGui::Button("Limpiar"))
    {
        std::lock_guard<std::mutex> lock (g_logsMutex) ;
        g_logs.clear();
        g_lastSectionStart = 0;
    }
    if (busy)
    {
        ImGui::SameLine();
        ImGui::TextColored(ImVec4(1.0f, 0.85f, 0.20f, 1.0f), "  [Procesando...]");
    }
    ImGui::Separator();
    ImGui::BeginChild("ConsoleScrollRegion", ImVec2(0, 0), false, ImGuiWindowFlags_HorizontalScrollbar);
    {
        std::lock_guard<std::mutex> lock (g_logsMutex) ;
        if (g_logs.empty())
        {
            ImGui::TextDisabled("Listo.");
        }
        else
        {
            for (const auto&entry : g_logs)
{
                ImVec4 col = getCategoryColor(entry.cat, entry.text);
                ImGui::TextColored(col, "%s", entry.text.c_str());
            }
        }
        if (g_scrollToBottom)
        {
            ImGui::SetScrollHereY(1.0f);
            g_scrollToBottom = false;
        }
    }
    ImGui::EndChild();
    ImGui::EndChild();
    ImGui::EndChild();
    ImGui::End();
    ImGui::Render();
    const float clear_color[4] = { N64_CONSOLE.x, N64_CONSOLE.y, N64_CONSOLE.z, 1.0f };
    g_pd3dDeviceContext->OMSetRenderTargets(1, &g_mainRenderTargetView, nullptr);
    g_pd3dDeviceContext->ClearRenderTargetView(g_mainRenderTargetView, clear_color);
    ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
    g_pSwapChain->Present(1, 0);
}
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







