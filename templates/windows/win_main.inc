// Punto de entrada del puerto de Windows. main.cpp lo incluye (con N64_WINDOWS) donde Android tiene android_main, para
// ver las mismas funciones y estado del motor: ventana Win32 + OpenGL (WGL), teclado / raton / XInput, y el mismo menu
// lateral deslizable.
#include <xinput.h>
#include <mmsystem.h>

std::string win_exe_dir();
AAssetManager* win_asset_manager();

namespace {

HWND g_hwnd = nullptr;
ANativeWindow g_nativeWindow{};
ANativeActivity g_activity;
android_app g_winApp;
std::string g_dataDir;

bool g_fullscreen = false;
WINDOWPLACEMENT g_windowedPlacement{ sizeof(WINDOWPLACEMENT) };
DWORD g_windowedStyle = 0;
bool g_minimized = false;
bool g_mouseInMenu = false;
bool g_quit = false;

uint16_t g_keyboardBits = 0;
int g_keyboardStickX = 0, g_keyboardStickY = 0;

typedef DWORD(WINAPI* XInputGetStateFn)(DWORD, XINPUT_STATE*);
XInputGetStateFn g_xinputGetState = nullptr;
bool g_xinputTried = false;
WORD g_lastPadButtons = 0;
int g_lastStickStep = 0;

void toggleFullscreen() {
    if (!g_fullscreen) {
        g_windowedStyle = (DWORD)GetWindowLongW(g_hwnd, GWL_STYLE);
        GetWindowPlacement(g_hwnd, &g_windowedPlacement);
        MONITORINFO monitor{ sizeof(MONITORINFO) };
        GetMonitorInfoW(MonitorFromWindow(g_hwnd, MONITOR_DEFAULTTONEAREST), &monitor);
        SetWindowLongW(g_hwnd, GWL_STYLE, (LONG)(g_windowedStyle & ~(WS_CAPTION | WS_THICKFRAME)));
        SetWindowPos(g_hwnd, HWND_TOP, monitor.rcMonitor.left, monitor.rcMonitor.top, monitor.rcMonitor.right - monitor.rcMonitor.left,
                     monitor.rcMonitor.bottom - monitor.rcMonitor.top, SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
        g_fullscreen = true;
    } else {
        SetWindowLongW(g_hwnd, GWL_STYLE, (LONG)g_windowedStyle);
        SetWindowPlacement(g_hwnd, &g_windowedPlacement);
        SetWindowPos(g_hwnd, nullptr, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
        g_fullscreen = false;
    }
    g_padDirty = true;
}

// Teclado: flechas = stick; X = A, C = B, Z = Z, A / S = L / R, I J K L = botones C, T F G H = cruceta, Enter = Start
uint16_t n64ButtonForVirtualKey(WPARAM key) {
    switch (key) {
        case 'X': return 0x8000;
        case 'C': return 0x4000;
        case 'Z': return 0x2000;
        case VK_RETURN: return 0x1000;
        case 'T': return 0x0800;
        case 'G': return 0x0400;
        case 'F': return 0x0200;
        case 'H': return 0x0100;
        case 'A': return 0x0020;
        case 'S': return 0x0010;
        case 'I': return 0x0008;
        case 'K': return 0x0004;
        case 'J': return 0x0002;
        case 'L': return 0x0001;
        default: return 0;
    }
}

void publishKeyboard() {
    g_keyBits = g_keyboardBits;
    int x = g_keyboardStickX * 80, y = g_keyboardStickY * 80;
    if (x && y) { x = x * 707 / 1000; y = y * 707 / 1000; }  // diagonal: la misma inclinacion que en recto
    g_gamepad.stickX = (int8_t)x; g_gamepad.stickY = (int8_t)y;
    publishGamepad();
    g_padDirty = true;
}

void clientSize(int& w, int& h) {
    RECT r{};
    GetClientRect(g_hwnd, &r);
    w = r.right - r.left; h = r.bottom - r.top;
}

void menuPointer(int phase, LPARAM lParam) {
    int w, h;
    clientSize(w, h);
    const float x = (float)(short)LOWORD(lParam), y = (float)(short)HIWORD(lParam);
    MenuAction action = MenuAction::None;
    if (phase == 0) { if (menu_pointer_down(0, x, y, w, h, action)) { g_mouseInMenu = true; SetCapture(g_hwnd); } }
    else if (phase == 1) { if (g_mouseInMenu) menu_pointer_move(0, x, y, w, h, action); }
    else if (g_mouseInMenu) { menu_pointer_up(0, x, y, w, h, action); g_mouseInMenu = false; ReleaseCapture(); }
    applyMenu(action);
    g_padDirty = true;
}

LRESULT CALLBACK windowProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
    switch (message) {
        case WM_CLOSE: g_quit = true; return 0;
        case WM_DESTROY: PostQuitMessage(0); return 0;
        case WM_SIZE:
            g_minimized = wParam == SIZE_MINIMIZED;
            g_hasFocus = !g_minimized;
            updatePause();
            g_padDirty = true;
            return 0;
        case WM_ERASEBKGND: return 1;
        case WM_KILLFOCUS:
            g_keyboardBits = 0; g_keyboardStickX = g_keyboardStickY = 0;
            publishKeyboard();
            if (g_mouseInMenu) { menu_pointer_cancel(); g_mouseInMenu = false; }
            return 0;
        case WM_SYSKEYDOWN:
            if (wParam == VK_RETURN && (lParam & (1 << 29))) { if (!(lParam & (1 << 30))) toggleFullscreen(); return 0; }
            break;
        case WM_KEYDOWN: case WM_KEYUP: {
            const bool down = message == WM_KEYDOWN, first = down && !(lParam & (1 << 30));
            if (wParam == VK_F11) { if (first) toggleFullscreen(); return 0; }
            if (wParam == VK_ESCAPE) { if (first) applyMenu(menu_toggle()); return 0; }
            if (menu_is_open()) {
                if (down) {
                    if (wParam == VK_UP) applyMenu(menu_key(MenuKey::Up));
                    else if (wParam == VK_DOWN) applyMenu(menu_key(MenuKey::Down));
                    else if (wParam == VK_LEFT) applyMenu(menu_key(MenuKey::Left));
                    else if (wParam == VK_RETURN || wParam == VK_SPACE) { if (first) applyMenu(menu_key(MenuKey::Select)); }
                    else if (wParam == VK_BACK) { if (first) applyMenu(menu_key(MenuKey::Back)); }
                    else if (wParam == VK_RIGHT) applyMenu(menu_key(MenuKey::Right));
                }
                return 0;
            }
            const uint16_t bit = n64ButtonForVirtualKey(wParam);
            if (bit) { if (down) g_keyboardBits |= bit; else g_keyboardBits &= (uint16_t)~bit; }
            else if (wParam == VK_LEFT || wParam == VK_RIGHT || wParam == VK_UP || wParam == VK_DOWN) {
                const bool left = GetKeyState(VK_LEFT) < 0, right = GetKeyState(VK_RIGHT) < 0, up = GetKeyState(VK_UP) < 0, downKey = GetKeyState(VK_DOWN) < 0;
                g_keyboardStickX = (right ? 1 : 0) - (left ? 1 : 0);
                g_keyboardStickY = (up ? 1 : 0) - (downKey ? 1 : 0);
            } else {
                return 0;
            }
            publishKeyboard();
            return 0;
        }
        case WM_LBUTTONDOWN: menuPointer(0, lParam); return 0;
        case WM_MOUSEMOVE: menuPointer(1, lParam); return 0;
        case WM_LBUTTONUP: menuPointer(2, lParam); return 0;
        case WM_CAPTURECHANGED:
            if (g_mouseInMenu && (HWND)lParam != hwnd) { menu_pointer_cancel(); g_mouseInMenu = false; }
            return 0;
        case WM_SETCURSOR:
            if (LOWORD(lParam) == HTCLIENT) { SetCursor(LoadCursorW(nullptr, MAKEINTRESOURCEW(32512))); return TRUE; }
            break;
    }
    return DefWindowProcW(hwnd, message, wParam, lParam);
}

// Mando de Xbox / PC (XInput, cargado al vuelo: sin dependencias en el enlace)
void pollXInput() {
    if (!g_xinputTried) {
        g_xinputTried = true;
        for (const char* name : { "xinput1_4.dll", "xinput1_3.dll", "xinput9_1_0.dll" })
            if (HMODULE lib = LoadLibraryA(name)) { g_xinputGetState = reinterpret_cast<XInputGetStateFn>(GetProcAddress(lib, "XInputGetState")); if (g_xinputGetState) break; }
    }
    if (!g_xinputGetState) return;
    XINPUT_STATE state{};
    if (g_xinputGetState(0, &state) != ERROR_SUCCESS) {
        if (g_axisBits || g_gamepad.stickX.load() || g_gamepad.stickY.load()) { g_axisBits = 0; g_gamepad.stickX = g_gamepad.stickY = 0; publishGamepad(); }
        return;
    }
    const XINPUT_GAMEPAD& pad = state.Gamepad;
    const WORD buttons = pad.wButtons;
    float x = pad.sThumbLX / 32767.f, y = pad.sThumbLY / 32767.f;
    const float length = std::hypot(x, y), dead = 0.2f;
    const float scale = length > dead ? std::min(1.f, (length - dead) / (0.95f - dead)) / length : 0.f;
    x *= scale; y *= scale;

    // Con el menu abierto el mando lo maneja: cruceta / stick = mover, A = elegir, B / Back = atras
    if (menu_is_open()) {
        const WORD pressed = (WORD)(buttons & ~g_lastPadButtons);
        if (pressed & XINPUT_GAMEPAD_DPAD_UP) applyMenu(menu_key(MenuKey::Up));
        if (pressed & XINPUT_GAMEPAD_DPAD_DOWN) applyMenu(menu_key(MenuKey::Down));
        if (pressed & XINPUT_GAMEPAD_DPAD_LEFT) applyMenu(menu_key(MenuKey::Left));
        if (pressed & XINPUT_GAMEPAD_DPAD_RIGHT) applyMenu(menu_key(MenuKey::Right));
        if (pressed & XINPUT_GAMEPAD_A) applyMenu(menu_key(MenuKey::Select));
        if (pressed & (XINPUT_GAMEPAD_B | XINPUT_GAMEPAD_START)) applyMenu(menu_key(MenuKey::Back));
        const int step = y > 0.6f ? 1 : y < -0.6f ? 2 : x < -0.6f ? 3 : x > 0.6f ? 4 : 0;
        if (step && step != g_lastStickStep) applyMenu(menu_key(step == 1 ? MenuKey::Up : step == 2 ? MenuKey::Down : step == 3 ? MenuKey::Left : MenuKey::Right));
        g_lastStickStep = step;
        if (pressed & XINPUT_GAMEPAD_BACK) applyMenu(menu_toggle());
        g_lastPadButtons = buttons;
        return;
    }
    if ((buttons & XINPUT_GAMEPAD_BACK) && !(g_lastPadButtons & XINPUT_GAMEPAD_BACK)) applyMenu(menu_toggle());
    g_lastPadButtons = buttons; g_lastStickStep = 0;

    uint16_t bits = 0;
    if (buttons & XINPUT_GAMEPAD_A) bits |= 0x8000;
    if (buttons & (XINPUT_GAMEPAD_X | XINPUT_GAMEPAD_B)) bits |= 0x4000;
    if (buttons & XINPUT_GAMEPAD_Y) bits |= 0x0008;
    if (buttons & XINPUT_GAMEPAD_LEFT_SHOULDER) bits |= 0x0020;
    if (buttons & XINPUT_GAMEPAD_RIGHT_SHOULDER) bits |= 0x0010;
    if (pad.bLeftTrigger > 100 || pad.bRightTrigger > 100) bits |= 0x2000;
    if (buttons & XINPUT_GAMEPAD_START) bits |= 0x1000;
    if (buttons & XINPUT_GAMEPAD_DPAD_UP) bits |= 0x0800;
    if (buttons & XINPUT_GAMEPAD_DPAD_DOWN) bits |= 0x0400;
    if (buttons & XINPUT_GAMEPAD_DPAD_LEFT) bits |= 0x0200;
    if (buttons & XINPUT_GAMEPAD_DPAD_RIGHT) bits |= 0x0100;
    const float rx = pad.sThumbRX / 32767.f, ry = pad.sThumbRY / 32767.f;  // stick derecho = botones C
    if (ry > 0.5f) bits |= 0x0008;
    if (ry < -0.5f) bits |= 0x0004;
    if (rx < -0.5f) bits |= 0x0002;
    if (rx > 0.5f) bits |= 0x0001;
    const int sx = (int)std::lround(x * 80.f), sy = (int)std::lround(y * 80.f);
    if (bits != g_axisBits || sx != g_gamepad.stickX.load() || sy != g_gamepad.stickY.load()) {
        g_axisBits = bits;
        g_gamepad.stickX = (int8_t)sx; g_gamepad.stickY = (int8_t)sy;
        publishGamepad();
        g_padDirty = true;
    }
}

LONG WINAPI crashFilter(EXCEPTION_POINTERS* info) {
    const std::string path = win_exe_dir() + "\\crash.txt";
    if (FILE* f = std::fopen(path.c_str(), "w")) {
        std::fprintf(f, "Excepcion 0x%08lX en %p (base %p)\nUltima funcion recompilada: 0x%08X\n", info->ExceptionRecord->ExceptionCode,
                     info->ExceptionRecord->ExceptionAddress, (void*)GetModuleHandleA(nullptr), g_lastFuncCall.load());
        std::fclose(f);
    }
    LOGE("Excepcion 0x%08lX en %p, ultima funcion 0x%08X", info->ExceptionRecord->ExceptionCode, info->ExceptionRecord->ExceptionAddress, g_lastFuncCall.load());
    return EXCEPTION_EXECUTE_HANDLER;
}

}  // namespace

int WINAPI WinMain(HINSTANCE instance, HINSTANCE, LPSTR, int show) {
    SetUnhandledExceptionFilter(crashFilter);
    SetProcessDPIAware();
    timeBeginPeriod(1);

    WNDCLASSEXW cls{ sizeof(cls) };
    cls.style = CS_OWNDC | CS_HREDRAW | CS_VREDRAW;
    cls.lpfnWndProc = windowProc; cls.hInstance = instance;
    cls.hIcon = LoadIconW(instance, MAKEINTRESOURCEW(1));
    cls.hIconSm = cls.hIcon;
    cls.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));
    cls.lpszClassName = L"N64RecompPort";
    RegisterClassExW(&cls);

    // Cliente 4:3 de 1024 x 768 (con los bordes de la ventana)
    RECT frame{ 0, 0, 1024, 768 };
    AdjustWindowRect(&frame, WS_OVERLAPPEDWINDOW, FALSE);
    g_hwnd = CreateWindowExW(0, cls.lpszClassName, L"N64 Recomp", WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT,
                             frame.right - frame.left, frame.bottom - frame.top, nullptr, nullptr, instance, nullptr);
    if (!g_hwnd) return 1;

    g_dataDir = win_exe_dir() + "\\data";
    CreateDirectoryA(g_dataDir.c_str(), nullptr);
    g_activity.internalDataPath = g_dataDir.c_str();
    g_activity.assetManager = win_asset_manager();
    g_winApp.activity = &g_activity;
    g_nativeWindow.hwnd = g_hwnd;
    g_winApp.window = &g_nativeWindow;
    g_androidApp = &g_winApp;
    tl_uiGeneration = ++g_uiOwner;
    g_activityResumed = true; g_hasFocus = true;

    if (!loadRomFromAssets(g_activity.assetManager)) {
        MessageBoxW(g_hwnd, L"No se encuentra assets\\normalized.z64 junto al .exe.", L"N64 Recomp", MB_ICONERROR);
        return 1;
    }
    if (g_romCopy.size() > 0x33) {  // titulo de la cabecera de la ROM
        std::string title((const char*)g_romCopy.data() + 0x20, 20);
        while (!title.empty() && (title.back() == ' ' || title.back() == 0)) title.pop_back();
        if (!title.empty()) SetWindowTextA(g_hwnd, title.c_str());
    }
    rcp_hle_init();
    loadSaves(g_activity.internalDataPath);
    loadCheats(&g_winApp);  // antes de arrancar los hilos del juego
    if (!initEgl(&g_nativeWindow, g_egl)) {
        MessageBoxW(g_hwnd, L"No se pudo crear un contexto OpenGL 3.3. Actualiza el controlador de la tarjeta grafica.", L"N64 Recomp", MB_ICONERROR);
        return 1;
    }
    rcp_hle_gl_lost(); menu_gl_lost();
    menu_init(&g_winApp);
    applySettings();
    g_stateOp = {};
    releaseControllers();
    if (&n64_guest_scheduler && n64_guest_scheduler) { gsched::init(&g_mqMutex, g_rdram); LOGI("Planificador de hilos por prioridad activo"); }
    std::thread(cpuThreadMain).detach();
    std::thread(vblankThreadMain).detach();
    std::thread(timerThreadMain).detach();
    loadFrameRateSupport();
    showFrameRateOption();
    applySettings();
    ShowWindow(g_hwnd, show == SW_HIDE ? SW_SHOWNORMAL : show);
    UpdateWindow(g_hwnd);

    uint32_t f = 0, frameSeq = 0;
    uint64_t lastDraw = 0;
    MSG msg{};
    while (!g_quit) {
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT) g_quit = true;
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        if (g_quit) break;
        if (g_background.load()) { Sleep(30); continue; }  // minimizada: ni dibuja ni consulta
        pollXInput();
        detectFrameRate();
        static uint64_t s_statusAt = 0;
        if (perfNowNs() - s_statusAt >= 2000000000ull) {  // cada 2 s: donde esta el juego (para depurar arranques que no avanzan)
            s_statusAt = perfNowNs();
            LOGI("STATUS: entry=0x%08X cpuRun=%d fault=%d dma=%u mmio=%u sp=%u draws=%u lastFn=0x%08X lastR=0x%08X lastW=0x%08X",
                 g_entryPoint, (int)g_cpuRunning.load(), (int)g_cpuFaulted.load(), g_dmaCount.load(), g_mmioOps.load(), g_spTasks.load(),
                 rcp_hle_get_draw_calls(), g_lastFuncCall.load(), g_lastMmioRead.load(), g_lastMmioWrite.load());
            std::string waiting;  // colas con un hilo bloqueado y el evento de libultra que las alimenta (si lo hay)
            {
                std::lock_guard<std::mutex> lk(g_mqMutex);
                static const char* const kEvent[16] = { "?", "?", "?", "?", "SP", "SI", "AI", "VI", "PI", "DP", "?", "?", "?", "?", "?", "?" };
                for (auto it = g_waitingQueues.begin(); it != g_waitingQueues.end(); it = g_waitingQueues.upper_bound(*it)) {
                    char entry[64];
                    std::snprintf(entry, sizeof(entry), " 0x%08X", *it);
                    waiting += entry;
                    for (int e = 0; e < OS_EVENT_COUNT; ++e) if (g_osEvents[e].mq == *it) waiting += std::string("(") + kEvent[e] + ")";
                }
                char events[160];
                std::snprintf(events, sizeof(events), "eventos: SP=0x%08X SI=0x%08X AI=0x%08X VI=0x%08X PI=0x%08X DP=0x%08X nativos=%d", g_osEvents[OS_EVENT_SP].mq,
                              g_osEvents[OS_EVENT_SI].mq, g_osEvents[OS_EVENT_AI].mq, g_osEvents[OS_EVENT_VI].mq, g_osEvents[OS_EVENT_PI].mq,
                              g_osEvents[OS_EVENT_DP].mq, (int)g_nativeEvents.load());
                LOGI("STATUS2: %s | esperando:%s", events, waiting.c_str());
            }
        }
        const uint64_t idle0 = perfNowNs();
        const uint32_t seq = rcp_hle_wait_frame(frameSeq, 4);
        g_renderPerf.idleNs += perfNowNs() - idle0;
        const bool padChanged = g_padDirty.exchange(false);
        stateTick();
        if (seq != frameSeq || padChanged || menu_needs_redraw() || perfNowNs() - lastDraw >= 50000000ull) {
            frameSeq = seq; lastDraw = perfNowNs();
            renderFrame(g_egl, f++);
        }
        logPerf();
    }
    flushSaves();
    g_activityResumed = false;
    updatePause();
    audio_out_close();
    menu_pointer_cancel();
    g_androidApp = nullptr;
    destroyEgl(g_egl);
    timeEndPeriod(1);
    TerminateProcess(GetCurrentProcess(), 0);  // los hilos del juego no se pueden detener: se cierra el proceso
    return 0;
}
