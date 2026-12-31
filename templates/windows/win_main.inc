#include <xinput.h>
#include <mmsystem.h>
#include "dualsense_hid.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <cwchar>
#include <vector>

namespace n64_aim {

inline uint32_t readBE32(const uint8_t* rdram, uint32_t vaddr) {
    const uint32_t phys = vaddr & 0x007FFFFFu;
    if (phys + 4u > 0x00800000u) return 0u;
    return (uint32_t(rdram[phys]) << 24) | (uint32_t(rdram[phys + 1]) << 16) |
           (uint32_t(rdram[phys + 2]) << 8) | uint32_t(rdram[phys + 3]);
}

inline float readBEF32(const uint8_t* rdram, uint32_t vaddr) {
    const uint32_t u = readBE32(rdram, vaddr);
    float f = 0.f;
    std::memcpy(&f, &u, sizeof(f));
    return std::isfinite(f) ? f : 0.f;
}

inline void writeBEF32(uint8_t* rdram, uint32_t vaddr, float val) {
    const uint32_t phys = vaddr & 0x007FFFFFu;
    if (phys + 4u > 0x00800000u || !std::isfinite(val)) return;
    uint32_t u = 0;
    std::memcpy(&u, &val, sizeof(u));
    rdram[phys]     = uint8_t((u >> 24) & 0xFFu);
    rdram[phys + 1] = uint8_t((u >> 16) & 0xFFu);
    rdram[phys + 2] = uint8_t((u >> 8) & 0xFFu);
    rdram[phys + 3] = uint8_t(u & 0xFFu);
}

inline bool isValidRdramPtr(uint32_t ptr) {
    return ptr >= 0x80000400u && ptr < 0x807FFF00u && (ptr & 3u) == 0u;
}

// GoldenEye 007 (NTSC-U: NGEE / NGE)
// Puntero de jugador en 0x80079EE0 -> yaw (+0x148), pitch (+0x158), crosshairX (+0x18C), crosshairY (+0x190)
inline bool applyGoldenEyeAim(uint8_t* rdram, float dx, float dy) {
    const uint32_t playerPtr = readBE32(rdram, 0x80079EE0u);
    if (!isValidRdramPtr(playerPtr)) return false;

    float yaw = readBEF32(rdram, playerPtr + 0x148u);
    float pitch = readBEF32(rdram, playerPtr + 0x158u);
    yaw += dx * 22.0f;
    while (yaw >= 360.f) yaw -= 360.f;
    while (yaw < 0.f) yaw += 360.f;
    pitch = std::clamp(pitch + dy * 22.0f, -85.f, 85.f);
    writeBEF32(rdram, playerPtr + 0x148u, yaw);
    writeBEF32(rdram, playerPtr + 0x158u, pitch);

    // Si la reticula de apuntado libre esta activa (coordenadas normalizadas -1..1)
    float crossX = readBEF32(rdram, playerPtr + 0x18Cu);
    float crossY = readBEF32(rdram, playerPtr + 0x190u);
    if (std::fabs(crossX) <= 1.2f && std::fabs(crossY) <= 1.2f) {
        crossX = std::clamp(crossX + dx * 0.85f, -0.95f, 0.95f);
        crossY = std::clamp(crossY - dy * 0.85f, -0.95f, 0.95f);
        writeBEF32(rdram, playerPtr + 0x18Cu, crossX);
        writeBEF32(rdram, playerPtr + 0x190u, crossY);
    }
    return true;
}

// Zelda: Ocarina of Time (NTSC-U: CZLE / CZL)
// Inyeccion directa en angulos de vista en primera persona / apuntado (GlobalContext -> vista FP)
inline bool applyOotAim(uint8_t* rdram, float dx, float dy) {
    // Buscamos el bloque activo de primera persona del jugador en RDRAM (estructura ActorPlayer)
    // Offset +0x850 (modo vista FP) y angulos de mira (+0x858 pitch float, +0x85C yaw float)
    const uint32_t globalCtx = readBE32(rdram, 0x801C84A0u);
    if (!isValidRdramPtr(globalCtx)) return false;
    const uint32_t playerActor = readBE32(rdram, globalCtx + 0x1C44u);
    if (!isValidRdramPtr(playerActor)) return false;

    const uint32_t fpFlag = readBE32(rdram, playerActor + 0x850u);
    if (fpFlag == 0u || fpFlag > 16u) return false;

    float fpPitch = readBEF32(rdram, playerActor + 0x858u);
    float fpYaw   = readBEF32(rdram, playerActor + 0x85Cu);
    if (std::fabs(fpPitch) > 3.2f || std::fabs(fpYaw) > 6.5f) return false;

    fpYaw   -= dx * 0.75f;
    fpPitch = std::clamp(fpPitch + dy * 0.75f, -1.25f, 1.25f);
    writeBEF32(rdram, playerActor + 0x858u, fpPitch);
    writeBEF32(rdram, playerActor + 0x85Cu, fpYaw);
    return true;
}

// Punto de entrada general por Game ID (extensible a nuevas ROMs)
inline bool tickRdramAim(uint8_t* rdram, const char* gameId, float dx, float dy) {
    if (!rdram || !gameId || (std::fabs(dx) < 1e-6f && std::fabs(dy) < 1e-6f)) return false;
    if (std::strncmp(gameId, "NGE", 3) == 0) return applyGoldenEyeAim(rdram, dx, dy);
    if (std::strncmp(gameId, "CZL", 3) == 0) return applyOotAim(rdram, dx, dy);
    return false;
}

} // namespace n64_aim

std::string win_exe_dir();
AAssetManager* win_asset_manager();

extern LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);
bool imgui_try_capture_pad(int padInput);
bool imgui_try_capture_key(int vkCode);
bool imgui_is_capturing();
bool imgui_consume_recalibrate();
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
typedef DWORD(WINAPI* XInputSetStateFn)(DWORD, XINPUT_VIBRATION*);
XInputSetStateFn g_xinputSetState = nullptr;
std::atomic<int> g_rumbleWanted{ 0 };
bool g_xinputTried = false;
WORD g_lastPadButtons = 0;
int g_lastStickStep = 0;

enum class ActivePadSource { None, XInput, DualSense, WinMM };
ActivePadSource g_activePadSource = ActivePadSource::None;

void setActivePadSource(ActivePadSource src, const char* detail = nullptr) {
    if (g_activePadSource == src) return;
    g_activePadSource = src;
    switch (src) {
        case ActivePadSource::None:      LOGI("Mando desconectado"); break;
        case ActivePadSource::XInput:    LOGI("Mando activo: XInput (%s)", detail ? detail : "0"); break;
        case ActivePadSource::DualSense: LOGI("Mando activo: DualSense PS5 (%s)", detail ? detail : "HID"); break;
        case ActivePadSource::WinMM:     LOGI("Mando activo: WinMM Joystick (%s)", detail ? detail : "0"); break;
    }
}

void clearGamepadAxes() {
    if (g_axisBits || g_gamepad.stickX.load() || g_gamepad.stickY.load()) {
        g_axisBits = 0; g_gamepad.stickX = 0; g_gamepad.stickY = 0;
        publishGamepad(); g_padDirty = true;
    }
}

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
constexpr uint16_t kN64SlotBits[BIND_COUNT] = {
    0x8000, 0x4000, 0x2000, 0x1000, 0x0020, 0x0010,
    0x0008, 0x0004, 0x0002, 0x0001, 0x0800, 0x0400, 0x0200, 0x0100
};

uint16_t n64ButtonForVirtualKey(WPARAM key) {
    const ControlMap& cm = menu_control_map();
    uint16_t mask = 0;
    for (int i = 0; i < BIND_COUNT; ++i)
        if (cm.slots[i].vk == (int)key) mask |= kN64SlotBits[i];
    return mask;
}


uint16_t processPadInputs(const bool act[PAD_INPUT_COUNT], bool prev[PAD_INPUT_COUNT], bool& captured) {
    captured = false;
    if (menu_is_capturing() || imgui_is_capturing()) {
        for (int p = 1; p < PAD_INPUT_COUNT; ++p) {
            if (act[p] && !prev[p] && (imgui_try_capture_pad(p) || (imgui_try_capture_pad(p) || menu_capture_pad(p)))) { g_padDirty = true; break; }
        }
        std::memcpy(prev, act, sizeof(bool) * PAD_INPUT_COUNT);
        captured = true;
        return 0;
    }
    std::memcpy(prev, act, sizeof(bool) * PAD_INPUT_COUNT);
    const ControlMap& cm = menu_control_map();
    uint16_t bits = 0;
    for (int i = 0; i < BIND_COUNT; ++i) {
        const int p1 = cm.slots[i].pad, p2 = cm.slots[i].padAlt;
        if ((p1 > PAD_NONE && p1 < PAD_INPUT_COUNT && act[p1]) ||
            (p2 > PAD_NONE && p2 < PAD_INPUT_COUNT && act[p2]))
            bits |= kN64SlotBits[i];
    }
    return bits;
}

void publishKeyboard() {
    g_keyBits = g_keyboardBits;
    int x = g_keyboardStickX * 80, y = g_keyboardStickY * 80;
    if (x && y) { x = x * 707 / 1000; y = y * 707 / 1000; }
    g_gamepad.stickX = (int8_t)x; g_gamepad.stickY = (int8_t)y;
    publishGamepad(); g_padDirty = true;
}

void clientSize(int& w, int& h) { RECT r{}; GetClientRect(g_hwnd, &r); w = r.right - r.left; h = r.bottom - r.top; }

void menuPointer(int phase, LPARAM lParam) {
    int w, h; clientSize(w, h);
    const float x = (float)(short)LOWORD(lParam), y = (float)(short)HIWORD(lParam);
    MenuAction action = MenuAction::None;
    if (phase == 0) { if (menu_pointer_down(0, x, y, w, h, action)) { g_mouseInMenu = true; SetCapture(g_hwnd); } }
    else if (phase == 1) { if (g_mouseInMenu) menu_pointer_move(0, x, y, w, h, action); }
    else if (g_mouseInMenu) { menu_pointer_up(0, x, y, w, h, action); g_mouseInMenu = false; ReleaseCapture(); }
    applyMenu(action); g_padDirty = true;
}

LRESULT CALLBACK windowProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
    if (message == WM_KEYDOWN && !(lParam & (1 << 30)) && (menu_is_capturing() || imgui_is_capturing())) { if (imgui_try_capture_key((int)wParam) || menu_capture_key((int)wParam)) g_padDirty = true; return 0; }
    if (ImGui_ImplWin32_WndProcHandler(hwnd, message, wParam, lParam)) return 1;
    switch (message) {
        case WM_CLOSE: g_quit = true; return 0;
        case WM_DESTROY: PostQuitMessage(0); return 0;
        case WM_SIZE:
            g_minimized = wParam == SIZE_MINIMIZED; g_hasFocus = !g_minimized;
            updatePause(); g_padDirty = true; return 0;
        case WM_ERASEBKGND: return 1;
        case WM_KILLFOCUS:
            g_keyboardBits = 0; g_keyboardStickX = g_keyboardStickY = 0; publishKeyboard();
            if (g_mouseInMenu) { menu_pointer_cancel(); g_mouseInMenu = false; }
            return 0;
        case WM_SYSKEYDOWN:
            if (wParam == VK_RETURN && (lParam & (1 << 29))) { if (!(lParam & (1 << 30))) toggleFullscreen(); return 0; }
            break;
        case WM_KEYDOWN: case WM_KEYUP: {
            const bool down = message == WM_KEYDOWN, first = down && !(lParam & (1 << 30));
            if (wParam == VK_F11) { if (first) toggleFullscreen(); return 0; }
            if (menu_is_capturing() || imgui_is_capturing()) { if (first && (imgui_try_capture_key((int)wParam) || (imgui_try_capture_key((int)wParam) || menu_capture_key((int)wParam)))) g_padDirty = true; return 0; } if (menu_is_capturing() || imgui_is_capturing()) { if (first && (imgui_try_capture_key((int)wParam) || (imgui_try_capture_key((int)wParam) || menu_capture_key((int)wParam)))) g_padDirty = true; return 0; } if (wParam == VK_ESCAPE) { if (first) applyMenu(menu_toggle()); return 0; }
        
    if (menu_is_open() && !menu_is_capturing() && !imgui_is_capturing()) {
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
                g_keyboardStickX = (right ? 1 : 0) - (left ? 1 : 0); g_keyboardStickY = (up ? 1 : 0) - (downKey ? 1 : 0);
            } else return 0;
            publishKeyboard(); return 0;
        }
        case WM_LBUTTONDOWN: if (menu_is_open()) return 0; menuPointer(0, lParam); return 0;
        case WM_MOUSEMOVE: if (menu_is_open()) return 0; menuPointer(1, lParam); return 0;
        case WM_LBUTTONUP: if (menu_is_open()) return 0; menuPointer(2, lParam); return 0;
        case WM_CAPTURECHANGED: if (g_mouseInMenu && (HWND)lParam != hwnd) { menu_pointer_cancel(); g_mouseInMenu = false; } return 0;
        case WM_SETCURSOR: if (LOWORD(lParam) == HTCLIENT) { SetCursor(LoadCursorW(nullptr, MAKEINTRESOURCEW(32512))); return TRUE; } break;
    }
    return DefWindowProcW(hwnd, message, wParam, lParam);
}
bool pollXInput() {
    if (!g_xinputTried) {
        g_xinputTried = true;
        for (const char* name : { "xinput1_4.dll", "xinput1_3.dll", "xinput9_1_0.dll" })
            if (HMODULE lib = LoadLibraryA(name)) { g_xinputGetState = reinterpret_cast<XInputGetStateFn>(GetProcAddress(lib, "XInputGetState")); g_xinputSetState = reinterpret_cast<XInputSetStateFn>(GetProcAddress(lib, "XInputSetState")); if (g_xinputGetState) break; }
    }
    if (!g_xinputGetState) return false;
    XINPUT_STATE state{}; DWORD activeIdx = 4;
    for (DWORD i = 0; i < 4; ++i) { if (g_xinputGetState(i, &state) == ERROR_SUCCESS) { activeIdx = i; break; } }
    if (activeIdx >= 4) return false;

    char idxBuf[32]; std::snprintf(idxBuf, sizeof(idxBuf), "slot %lu", activeIdx);
    setActivePadSource(ActivePadSource::XInput, idxBuf);
    {
        static int applied = 0;
        const int wanted = menu_is_open() ? 0 : g_rumbleWanted.load();
        if (wanted != applied && g_xinputSetState) {
            XINPUT_VIBRATION vibration{ (WORD)(wanted ? 48000 : 0), (WORD)(wanted ? 32000 : 0) };
            g_xinputSetState(activeIdx, &vibration);
            applied = wanted;
        }
    }

    const XINPUT_GAMEPAD& pad = state.Gamepad; const WORD buttons = pad.wButtons;
    float x = pad.sThumbLX / 32767.f, y = pad.sThumbLY / 32767.f;
    const float length = std::hypot(x, y), dead = 0.2f;
    const float scale = length > dead ? std::min(1.f, (length - dead) / (0.95f - dead)) / length : 0.f;
    x *= scale; y *= scale;


    if (menu_is_open() && !menu_is_capturing() && !imgui_is_capturing()) {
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
        g_lastPadButtons = buttons; return true;
    }
    if ((buttons & XINPUT_GAMEPAD_BACK) && !(g_lastPadButtons & XINPUT_GAMEPAD_BACK)) applyMenu(menu_toggle());
    g_lastPadButtons = buttons; g_lastStickStep = 0;

    bool act[PAD_INPUT_COUNT]{};
    act[PAD_SOUTH] = (buttons & XINPUT_GAMEPAD_A) != 0; act[PAD_EAST] = (buttons & XINPUT_GAMEPAD_B) != 0;
    act[PAD_WEST] = (buttons & XINPUT_GAMEPAD_X) != 0; act[PAD_NORTH] = (buttons & XINPUT_GAMEPAD_Y) != 0;
    act[PAD_L1] = (buttons & XINPUT_GAMEPAD_LEFT_SHOULDER) != 0; act[PAD_R1] = (buttons & XINPUT_GAMEPAD_RIGHT_SHOULDER) != 0;
    act[PAD_L2] = pad.bLeftTrigger > 100; act[PAD_R2] = pad.bRightTrigger > 100;
    act[PAD_START] = (buttons & XINPUT_GAMEPAD_START) != 0; act[PAD_SELECT] = (buttons & XINPUT_GAMEPAD_BACK) != 0;
    act[PAD_L3] = (buttons & XINPUT_GAMEPAD_LEFT_THUMB) != 0; act[PAD_R3] = (buttons & XINPUT_GAMEPAD_RIGHT_THUMB) != 0;
    act[PAD_DPAD_UP] = (buttons & XINPUT_GAMEPAD_DPAD_UP) != 0; act[PAD_DPAD_DOWN] = (buttons & XINPUT_GAMEPAD_DPAD_DOWN) != 0;
    act[PAD_DPAD_LEFT] = (buttons & XINPUT_GAMEPAD_DPAD_LEFT) != 0; act[PAD_DPAD_RIGHT] = (buttons & XINPUT_GAMEPAD_DPAD_RIGHT) != 0;
    const float rx = pad.sThumbRX / 32767.f, ry = pad.sThumbRY / 32767.f;
    const float dzR = std::clamp(menu_settings().stickRightDeadzone / 100.f, 0.10f, 0.75f);
    menu_set_stick_telemetry(pad.sThumbLX / 32767.f, pad.sThumbLY / 32767.f, x, y, rx, ry, (std::fabs(rx) > dzR ? rx : 0.f), (std::fabs(ry) > dzR ? ry : 0.f));
    act[PAD_RS_UP] = ry > 0.5f; act[PAD_RS_DOWN] = ry < -0.5f; act[PAD_RS_LEFT] = rx < -0.5f; act[PAD_RS_RIGHT] = rx > 0.5f;
    static bool s_xiPrev[PAD_INPUT_COUNT]{};
    bool captured = false;
    uint16_t bits = processPadInputs(act, s_xiPrev, captured);
    if (captured) return true;
    const int sx = (int)std::lround(x * 80.f), sy = (int)std::lround(y * 80.f);
    if (bits != g_axisBits || sx != g_gamepad.stickX.load() || sy != g_gamepad.stickY.load()) {
        g_axisBits = bits; g_gamepad.stickX = (int8_t)sx; g_gamepad.stickY = (int8_t)sy;
        publishGamepad(); g_padDirty = true;
    }
    return true;
}

static n64_win::DualSenseHid g_dualsense;
static n64_win::DualSenseState g_dsState;
static bool g_dsPrevMenuBtn = false;
static uint16_t g_dsPrevMenuMask = 0;
static int g_dsLastStickStep = 0;

static bool g_rdramGyroActive = false;
static float g_rdramGyroDx = 0.f, g_rdramGyroDy = 0.f;
bool pollDualSense() {
    n64_win::DualSenseState st{};
    if (!g_dualsense.poll(st) || !st.connected) { g_dsPrevMenuBtn = false; g_dsPrevMenuMask = 0; g_dsLastStickStep = 0; return false; }
    g_dsState = st;
    {
        static int applied = 0;
        const int wanted = menu_is_open() ? 0 : g_rumbleWanted.load();
        if (wanted != applied && g_dualsense.setFeedback(wanted ? 180 : 0, wanted ? 120 : 0)) applied = wanted;
    }
    static float s_biasX = 0.f, s_biasY = 0.f, s_biasZ = 0.f;
    static double s_calSumX = 0.0, s_calSumY = 0.0, s_calSumZ = 0.0;
    static int s_calCount = 0;
    static ULONGLONG s_calStartMs = 0;
    static bool s_biasLoaded = false;

    if (!s_biasLoaded) {
        s_biasLoaded = true;
        if (menu_settings().gyroCalibrated) {
            s_biasX = menu_settings().gyroBiasX;
            s_biasY = menu_settings().gyroBiasY;
            s_biasZ = menu_settings().gyroBiasZ;
        } else {
            s_calStartMs = GetTickCount64();
            s_calSumX = s_calSumY = s_calSumZ = 0.0;
            s_calCount = 0;
        }
    }
    if (menu_consume_gyro_recalibrate() || imgui_consume_recalibrate()) {
        s_calStartMs = GetTickCount64();
        s_calSumX = s_calSumY = s_calSumZ = 0.0;
        s_calCount = 0;
    }

    float calibProgress = 0.f;
    if (s_calStartMs != 0) {
        const ULONGLONG elapsed = GetTickCount64() - s_calStartMs;
        if (elapsed < 3000) {
            s_calSumX += st.gyro_x; s_calSumY += st.gyro_y; s_calSumZ += st.gyro_z;
            ++s_calCount;
            calibProgress = std::clamp(elapsed / 3000.f, 0.01f, 0.99f);
        } else {
            if (s_calCount > 0) {
                s_biasX = float(s_calSumX / s_calCount);
                s_biasY = float(s_calSumY / s_calCount);
                s_biasZ = float(s_calSumZ / s_calCount);
                menu_save_gyro_bias(s_biasX, s_biasY, s_biasZ);
            }
            s_calStartMs = 0;
            calibProgress = 1.f;
        }
    }

    const float liveDx = -(st.gyro_y - s_biasY);
    const float liveDy = (st.gyro_x - s_biasX);
    const float liveNoise = std::hypot(liveDx, liveDy);
    menu_set_gyro_telemetry(liveDx, liveDy, liveNoise, calibProgress);
    int s_calibSamples = (s_calStartMs != 0) ? 1 : 0;

    setActivePadSource(ActivePadSource::DualSense, st.is_bluetooth ? "Bluetooth" : "USB");

    float x = st.lx, y = st.ly;
    const float length = std::hypot(x, y), dead = std::clamp(menu_settings().stickLeftDeadzone / 100.f, 0.05f, 0.35f);
    const float scale = length > dead ? std::min(1.f, (length - dead) / (0.95f - dead)) / length : 0.f;
    x *= scale; y *= scale;
    const float dzR = std::clamp(menu_settings().stickRightDeadzone / 100.f, 0.10f, 0.75f);
    const float rOutX = (std::fabs(st.rx) > dzR) ? st.rx : 0.f;
    const float rOutY = (std::fabs(st.ry) > dzR) ? st.ry : 0.f;
    menu_set_stick_telemetry(st.lx, st.ly, x, y, st.rx, st.ry, rOutX, rOutY);

    const bool menuBtn = st.create_btn || st.ps_btn;
    const bool menuPressed = menuBtn && !g_dsPrevMenuBtn;
    g_dsPrevMenuBtn = menuBtn;


    uint16_t curMask = 0;
    if (st.dpad == 0 || st.dpad == 1 || st.dpad == 7) curMask |= 1 << 0;
    if (st.dpad == 3 || st.dpad == 4 || st.dpad == 5) curMask |= 1 << 1;
    if (st.dpad == 6) curMask |= 1 << 2;
    if (st.dpad == 2) curMask |= 1 << 3;
    if (st.cross) curMask |= 1 << 4;
    if (st.circle || st.options_btn) curMask |= 1 << 5;
    if (menu_is_open() && !menu_is_capturing() && !imgui_is_capturing()) {
        const uint16_t pressed = static_cast<uint16_t>(curMask & ~g_dsPrevMenuMask);
        g_dsPrevMenuMask = curMask;
        if (pressed & (1 << 0)) applyMenu(menu_key(MenuKey::Up));
        if (pressed & (1 << 1)) applyMenu(menu_key(MenuKey::Down));
        if (pressed & (1 << 2)) applyMenu(menu_key(MenuKey::Left));
        if (pressed & (1 << 3)) applyMenu(menu_key(MenuKey::Right));
        if (pressed & (1 << 4)) applyMenu(menu_key(MenuKey::Select));
        if (pressed & (1 << 5)) applyMenu(menu_key(MenuKey::Back));
        const int step = y > 0.6f ? 1 : y < -0.6f ? 2 : x < -0.6f ? 3 : x > 0.6f ? 4 : 0;
        if (step && step != g_dsLastStickStep) applyMenu(menu_key(step == 1 ? MenuKey::Up : step == 2 ? MenuKey::Down : step == 3 ? MenuKey::Left : MenuKey::Right));
        g_dsLastStickStep = step;
        if (menuPressed) applyMenu(menu_toggle());
        return true;
    }
    if (menuPressed) applyMenu(menu_toggle());
    // Durante el mapeo (menu abierto) se sigue la mascara actual: el boton recien asignado, aun apretado, no debe contar como pulsacion nueva (B cerraba el menu)
    g_dsPrevMenuMask = menu_is_open() ? curMask : 0; g_dsLastStickStep = 0;

    bool act[PAD_INPUT_COUNT]{};
    act[PAD_SOUTH] = st.cross; act[PAD_EAST] = st.circle; act[PAD_WEST] = st.square; act[PAD_NORTH] = st.triangle;
    act[PAD_L1] = st.l1; act[PAD_R1] = st.r1;
    act[PAD_L2] = (st.l2 > 0.35f || st.l2_btn); act[PAD_R2] = (st.r2 > 0.35f || st.r2_btn);
    act[PAD_START] = st.options_btn; act[PAD_SELECT] = st.create_btn;
    act[PAD_L3] = st.l3; act[PAD_R3] = st.r3;
    act[PAD_DPAD_UP] = (st.dpad == 0 || st.dpad == 1 || st.dpad == 7);
    act[PAD_DPAD_DOWN] = (st.dpad == 3 || st.dpad == 4 || st.dpad == 5);
    act[PAD_DPAD_LEFT] = (st.dpad == 5 || st.dpad == 6 || st.dpad == 7);
    act[PAD_DPAD_RIGHT] = (st.dpad == 1 || st.dpad == 2 || st.dpad == 3);
    const float rDead = std::clamp(menu_settings().stickRightDeadzone / 100.f, 0.10f, 0.75f);
    act[PAD_RS_UP] = (st.ry > rDead); act[PAD_RS_DOWN] = (st.ry < -rDead);
    act[PAD_RS_LEFT] = (st.rx < -rDead); act[PAD_RS_RIGHT] = (st.rx > rDead);
    static bool s_dsPrev[PAD_INPUT_COUNT]{};
    bool captured = false;
    uint16_t bits = processPadInputs(act, s_dsPrev, captured);
    if (captured) return true;

    static float s_smoothGx = 0.f, s_smoothGy = 0.f;
    const int gMode = menu_settings().gyroMode;
    const int trig = menu_settings().gyroTriggerPad;
    static bool s_gyroToggled = false, s_prevTrigDown = false;
    const bool trigDown = (trig > 0 && trig < PAD_INPUT_COUNT && act[trig]);
    if (gMode == 2) {
        if (trigDown && !s_prevTrigDown) {
            s_gyroToggled = !s_gyroToggled;
            if (s_gyroToggled) { s_calibSamples = 15; }
        }
    } else {
        s_gyroToggled = false;
    }
    s_prevTrigDown = trigDown;
    const bool gActive = (gMode == 3) || (gMode == 1 && trigDown) || (gMode == 2 && s_gyroToggled);

    static float s_wiiPtrX = 0.f, s_wiiPtrY = 0.f;
    static bool s_prevGActive = false;
    static ULONGLONG s_lastPtrMs = 0;
    const ULONGLONG ptrNowMs = GetTickCount64();
    const float ptrDt = s_lastPtrMs ? std::min(0.05f, (ptrNowMs - s_lastPtrMs) / 1000.f) : 0.016f;
    s_lastPtrMs = ptrNowMs;

    if (s_calibSamples > 0 || (gActive && !s_prevGActive)) {
        s_wiiPtrX = 0.f;
        s_wiiPtrY = 0.f;
    }
    s_prevGActive = gActive;

    const int aimStyle = std::clamp(menu_settings().gyroAimStyle, 0, 2);
    g_rdramGyroActive = gActive && (aimStyle == 2);

    if (gActive) {
        const float sens = (menu_settings().gyroSensitivity / 100.f) * 1.15f;
        const int hMode = menu_settings().gyroHorizMode;
        const float yawVal = -(st.gyro_y - s_biasY);
        const float rollVal = -(st.gyro_z - s_biasZ);
        float rawX = (hMode == 1) ? rollVal : (hMode == 2 ? (yawVal + rollVal * 0.45f) : yawVal);
        float rawY = (st.gyro_x - s_biasX) * (menu_settings().gyroInvertY ? -1.f : 1.f);
        if (std::fabs(rawX) < 0.018f) rawX = 0.f;
        if (std::fabs(rawY) < 0.018f) rawY = 0.f;
        s_smoothGx = s_smoothGx * 0.25f + rawX * 0.75f;
        s_smoothGy = s_smoothGy * 0.25f + rawY * 0.75f;

        auto microBoost = [](float v) {
            const float mag = std::fabs(v);
            if (mag < 0.014f) return 0.f;
            return (v > 0.f ? 1.f : -1.f) * std::pow(mag, 0.78f);
        };

        if (aimStyle == 2) {
            const std::string exeDir = win_exe_dir();
            const size_t sl = exeDir.find_last_of("\\/");
            const char* gid = (sl != std::string::npos) ? (exeDir.c_str() + sl + 1) : exeDir.c_str();
            const float stepDx = microBoost(s_smoothGx) * sens * ptrDt * 2.1f;
            const float stepDy = microBoost(s_smoothGy) * sens * ptrDt * 2.1f;
            if (!n64_aim::tickRdramAim(g_rdram, gid, stepDx, stepDy)) {
                s_wiiPtrX = std::clamp(s_wiiPtrX + stepDx, -1.f, 1.f);
                s_wiiPtrY = std::clamp(s_wiiPtrY + stepDy, -1.f, 1.f);
                x = std::clamp(x + s_wiiPtrX, -1.f, 1.f);
                y = std::clamp(y + s_wiiPtrY, -1.f, 1.f);
            }
        } else if (menu_settings().gyroTarget == 1) {
            const float cThresh = 0.14f / std::max(0.4f, menu_settings().gyroSensitivity / 100.f);
            if (s_smoothGx < -cThresh) bits |= 0x0002u;
            if (s_smoothGx >  cThresh) bits |= 0x0001u;
            if (s_smoothGy >  cThresh) bits |= 0x0008u;
            if (s_smoothGy < -cThresh) bits |= 0x0004u;
        } else if (aimStyle == 1) {
            s_wiiPtrX = std::clamp(s_wiiPtrX + microBoost(s_smoothGx) * sens * ptrDt * 2.1f, -1.f, 1.f);
            s_wiiPtrY = std::clamp(s_wiiPtrY + microBoost(s_smoothGy) * sens * ptrDt * 2.1f, -1.f, 1.f);
            x = std::clamp(x + s_wiiPtrX, -1.f, 1.f);
            y = std::clamp(y + s_wiiPtrY, -1.f, 1.f);
        } else {
            const float dzFloor = std::clamp(menu_settings().gyroDeadzone / 100.f, 0.f, 0.35f);
            auto naturalMap = [sens, dzFloor, &microBoost](float v) {
                const float b = microBoost(v);
                if (b == 0.f) return 0.f;
                const float sign = b > 0.f ? 1.f : -1.f;
                return sign * std::min(1.f, dzFloor + std::fabs(b) * sens);
            };
            x = std::clamp(x + naturalMap(s_smoothGx), -1.f, 1.f);
            y = std::clamp(y + naturalMap(s_smoothGy), -1.f, 1.f);
        }
    } else {
        s_smoothGx = 0.f;
        s_smoothGy = 0.f;
        s_wiiPtrX = 0.f;
        s_wiiPtrY = 0.f;
    }
    const int sx = (int)std::lround(x * 80.f), sy = (int)std::lround(y * 80.f);
    if (bits != g_axisBits || sx != g_gamepad.stickX.load() || sy != g_gamepad.stickY.load()) {
        g_axisBits = bits; g_gamepad.stickX = (int8_t)sx; g_gamepad.stickY = (int8_t)sy;
        publishGamepad(); g_padDirty = true;
    }
    return true;
}
static DWORD g_winmmPrevButtons = 0;
static int g_winmmLastStickStep = 0;

// winmm (joyGetPosEx) hace que dinput.dll rehaga cada 20 s su lista de dispositivos HID, y esa rutina (DIHid_CheckHidList)
// lee la entrada siguiente a la ultima y, si no esta a cero, pone 104 bytes a cero fuera del bloque: era el cierre
// 0xC0000374. Solo se usa winmm si hay un mando HID que ni XInput ni el DualSense atienden
static bool hayMandoWinMM() {
    static ULONGLONG s_siguiente = 0;
    static bool s_hay = false;
    const ULONGLONG now = GetTickCount64();
    if (now < s_siguiente) return s_hay;
    s_siguiente = now + 3000;
    s_hay = false;
    UINT n = 0;
    if (GetRawInputDeviceList(nullptr, &n, sizeof(RAWINPUTDEVICELIST)) != 0 || !n) return false;
    std::vector<RAWINPUTDEVICELIST> list(n);
    const UINT got = GetRawInputDeviceList(list.data(), &n, sizeof(RAWINPUTDEVICELIST));
    if (got == (UINT)-1) return false;
    for (UINT i = 0; i < got; ++i) {
        if (list[i].dwType != RIM_TYPEHID) continue;
        RID_DEVICE_INFO info{}; info.cbSize = sizeof(info);
        UINT size = sizeof(info);
        if (GetRawInputDeviceInfoW(list[i].hDevice, RIDI_DEVICEINFO, &info, &size) == (UINT)-1) continue;
        if (info.hid.usUsagePage != 1 || (info.hid.usUsage != 4 && info.hid.usUsage != 5)) continue;  // joystick o gamepad
        wchar_t name[512]{};
        UINT len = 511;
        if (GetRawInputDeviceInfoW(list[i].hDevice, RIDI_DEVICENAME, name, &len) == (UINT)-1) continue;
        if (std::wcsstr(name, L"IG_") || std::wcsstr(name, L"ig_")) continue;  // XInput
        s_hay = true;
        break;
    }
    return s_hay;
}

bool pollWinMM() {
    if (!hayMandoWinMM()) return false;
    const UINT numDevs = joyGetNumDevs();
    if (numDevs == 0) return false;
    JOYINFOEX ji{}; ji.dwSize = sizeof(ji); ji.dwFlags = JOY_RETURNALL | JOY_RETURNPOVCTS;
    UINT foundId = UINT_MAX;
    for (UINT id = 0; id < std::min(numDevs, 16u); ++id) { if (joyGetPosEx(id, &ji) == JOYERR_NOERROR) { foundId = id; break; } }
    if (foundId == UINT_MAX) { g_winmmPrevButtons = 0; g_winmmLastStickStep = 0; return false; }

    char idBuf[32]; std::snprintf(idBuf, sizeof(idBuf), "id %u", foundId);
    setActivePadSource(ActivePadSource::WinMM, idBuf);

    float x = ((float)ji.dwXpos - 32767.5f) / 32767.5f, y = -((float)ji.dwYpos - 32767.5f) / 32767.5f;
    const float length = std::hypot(x, y), dead = 0.18f;
    const float scale = length > dead ? std::min(1.f, (length - dead) / (0.95f - dead)) / length : 0.f;
    x *= scale; y *= scale;

    const DWORD btn = ji.dwButtons, pressed = btn & ~g_winmmPrevButtons; g_winmmPrevButtons = btn;
    const bool upPov = (ji.dwPOV != JOY_POVCENTERED) && (ji.dwPOV >= 31500 || ji.dwPOV <= 4500);
    const bool rightPov = (ji.dwPOV != JOY_POVCENTERED) && (ji.dwPOV >= 4500 && ji.dwPOV <= 13500);
    const bool downPov = (ji.dwPOV != JOY_POVCENTERED) && (ji.dwPOV >= 13500 && ji.dwPOV <= 22500);
    const bool leftPov = (ji.dwPOV != JOY_POVCENTERED) && (ji.dwPOV >= 22500 && ji.dwPOV <= 31500);
    const bool menuToggle = (pressed & ((1u << 8) | (1u << 12))) != 0;


    if (menu_is_open() && !menu_is_capturing() && !imgui_is_capturing()) {
        if (upPov) applyMenu(menu_key(MenuKey::Up)); if (downPov) applyMenu(menu_key(MenuKey::Down));
        if (leftPov) applyMenu(menu_key(MenuKey::Left)); if (rightPov) applyMenu(menu_key(MenuKey::Right));
        if (pressed & (1u << 1)) applyMenu(menu_key(MenuKey::Select));
        if (pressed & ((1u << 2) | (1u << 9))) applyMenu(menu_key(MenuKey::Back));
        const int step = y > 0.6f ? 1 : y < -0.6f ? 2 : x < -0.6f ? 3 : x > 0.6f ? 4 : 0;
        if (step && step != g_winmmLastStickStep) applyMenu(menu_key(step == 1 ? MenuKey::Up : step == 2 ? MenuKey::Down : step == 3 ? MenuKey::Left : MenuKey::Right));
        g_winmmLastStickStep = step;
        if (menuToggle) applyMenu(menu_toggle());
        return true;
    }
    if (menuToggle) applyMenu(menu_toggle());
    g_winmmLastStickStep = 0;

    uint16_t bits = 0;
    if (btn & (1u << 1)) bits |= 0x8000;
    if (btn & ((1u << 0) | (1u << 2))) bits |= 0x4000;
    if (btn & (1u << 3)) bits |= 0x0008;
    if (btn & (1u << 4)) bits |= 0x0020; if (btn & (1u << 5)) bits |= 0x0010;
    if (btn & ((1u << 6) | (1u << 7))) bits |= 0x2000;
    if (btn & (1u << 9)) bits |= 0x1000;
    if (upPov) bits |= 0x0800; if (downPov) bits |= 0x0400; if (leftPov) bits |= 0x0200; if (rightPov) bits |= 0x0100;
    const float rx = ((float)ji.dwZpos - 32767.5f) / 32767.5f, ry = -((float)ji.dwRpos - 32767.5f) / 32767.5f;
    if (ry > 0.5f) bits |= 0x0008; if (ry < -0.5f) bits |= 0x0004; if (rx < -0.5f) bits |= 0x0002; if (rx > 0.5f) bits |= 0x0001;
    const int sx = (int)std::lround(x * 80.f), sy = (int)std::lround(y * 80.f);
    if (bits != g_axisBits || sx != g_gamepad.stickX.load() || sy != g_gamepad.stickY.load()) {
        g_axisBits = bits; g_gamepad.stickX = (int8_t)sx; g_gamepad.stickY = (int8_t)sy;
        publishGamepad(); g_padDirty = true;
    }
    return true;
}

void pollControllers() {
    if (pollDualSense() || pollXInput() || pollWinMM()) return;
    setActivePadSource(ActivePadSource::None); clearGamepadAxes();
}

// Pruebas largas sin nadie delante (N64_AUTOPLAY=1): el propio runtime pulsa botones, sin depender del foco de la
// ventana. Va por g_xrPad, que en Windows no usa ningun mando real. Primero Start / A para pasar menus y despues
// juega: avanza, gira y pulsa A, B y Z; un Start suelto cada minuto por si quedo en un menu.
// Ojo: en partida Start PAUSA (imagen quieta y sin sonido, parece un cuelgue). Para medir una partida seguida,
// N64_AUTOPLAY=<segundos> deja de pulsar Start a partir de ese segundo
// Guion de pruebas (N64_GUION=<fichero>): para menus que la pulsacion automatica no sabe cruzar (elegir personaje
// o equipo). Cada linea: segundo duracion botones [x y]; botones unidos con + (A B Z S L R CU CD CL CR DU DD DL
// DR) o - si ninguno. Mientras haya guion manda el, tambien el silencio entre lineas
struct PasoGuion { uint64_t desde, hasta; uint16_t botones; int x, y; };
static std::vector<PasoGuion> cargarGuion() {
    std::vector<PasoGuion> pasos;
    const char* ruta = std::getenv("N64_GUION");
    FILE* f = ruta ? std::fopen(ruta, "r") : nullptr;
    if (!f) return pasos;
    static const struct { const char* nombre; uint16_t bit; } kBot[] = {
        {"A", 0x8000}, {"B", 0x4000}, {"Z", 0x2000}, {"S", 0x1000}, {"DU", 0x800}, {"DD", 0x400}, {"DL", 0x200},
        {"DR", 0x100}, {"L", 0x20}, {"R", 0x10}, {"CU", 8}, {"CD", 4}, {"CL", 2}, {"CR", 1} };
    char linea[160], botones[96];
    while (std::fgets(linea, sizeof(linea), f)) {
        double seg = 0, dur = 0; int x = 0, y = 0;
        if (std::sscanf(linea, "%lf %lf %95s %d %d", &seg, &dur, botones, &x, &y) < 3) continue;
        uint16_t bits = 0;
        for (char* t = std::strtok(botones, "+"); t; t = std::strtok(nullptr, "+"))
            for (const auto& k : kBot) if (!std::strcmp(t, k.nombre)) bits |= k.bit;
        pasos.push_back({ (uint64_t)(seg * 1000), (uint64_t)((seg + dur) * 1000), bits, x, y });
    }
    std::fclose(f);
    return pasos;
}

static void autoplayTick() {
    static const char* s_env = std::getenv("N64_AUTOPLAY");
    if (!s_env) return;
    static const uint64_t s_startLimit = std::atoi(s_env) > 1 ? (uint64_t)std::atoi(s_env) * 1000ull : ~0ull;
    static const uint64_t s_start = perfNowNs();
    static uint16_t s_last = 0;
    const uint64_t ms = (perfNowNs() - s_start) / 1000000ull;
    const uint16_t A = 0x8000, B = 0x4000, Z = 0x2000, START = 0x1000, R = 0x0010;
    uint16_t buttons = 0; int x = 0, y = 0;
    static const std::vector<PasoGuion> s_guion = cargarGuion();
    if (!s_guion.empty()) {
        for (const auto& p : s_guion) if (ms >= p.desde && ms < p.hasta) { buttons = p.botones; x = p.x; y = p.y; }
    }
    else if (ms < 8000) {}                                   // logotipos: sin tocar nada
    else if (ms < 60000) {                                   // menus: Start, A, R, A (Mischief Makers pasa el texto con L o R)
        const uint64_t t = ms % 4500;
        if (t < 150) buttons = START; else if ((t >= 1500 && t < 1650) || (t >= 3000 && t < 3150)) buttons = A; else if (t >= 2250 && t < 2400) buttons = R;
    } else {                                                 // juego
        static const int kStick[8][2] = { {0,80}, {0,80}, {60,55}, {0,80}, {-60,55}, {0,80}, {80,0}, {-80,0} };
        const int* d = kStick[(ms / 2500) % 8]; x = d[0]; y = d[1];
        if (ms % 2000 < 1400) buttons |= A;
        if (ms % 5000 < 150) buttons |= B;
        if (ms % 7000 < 300) buttons |= Z;
        if (ms % 9000 >= 4500 && ms % 9000 < 4650) buttons |= R;
        if (ms % 60000 < 150) buttons = START;
        // Muchos menus de pausa no responden hasta ver el stick en reposo (WCW Backstage Assault)
        if (ms % 60000 < 6000) { x = 0; y = 0; }
    }
    if (ms >= s_startLimit) buttons &= (uint16_t)~START;
    g_xrPad.latched.fetch_or((uint16_t)(buttons & ~s_last));
    s_last = buttons; g_xrPad.buttons = buttons; g_xrPad.stickX = (int8_t)x; g_xrPad.stickY = (int8_t)y;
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

// Pedido por el juego (Rumble Pak emulado); lo aplica el hilo de entrada al mando conectado
extern "C" void n64_set_rumble(int on) { g_rumbleWanted.store(on); }

#include "imgui_menu.inc"

int WINAPI WinMain(HINSTANCE instance, HINSTANCE, LPSTR, int show) {
    SetUnhandledExceptionFilter(crashFilter); SetProcessDPIAware(); timeBeginPeriod(1);
    WNDCLASSEXW cls{ sizeof(cls) }; cls.style = CS_OWNDC | CS_HREDRAW | CS_VREDRAW;
    cls.lpfnWndProc = windowProc; cls.hInstance = instance;
    cls.hIcon = LoadIconW(instance, MAKEINTRESOURCEW(1)); cls.hIconSm = cls.hIcon;
    cls.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512)); cls.lpszClassName = L"N64RecompPort";
    RegisterClassExW(&cls);

    RECT frame{ 0, 0, 1024, 768 }; AdjustWindowRect(&frame, WS_OVERLAPPEDWINDOW, FALSE);
    g_hwnd = CreateWindowExW(0, cls.lpszClassName, L"N64 Recomp", WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT,
                             frame.right - frame.left, frame.bottom - frame.top, nullptr, nullptr, instance, nullptr);
    if (!g_hwnd) return 1;

    g_dataDir = win_exe_dir() + "\\data"; CreateDirectoryA(g_dataDir.c_str(), nullptr);
    g_activity.internalDataPath = g_dataDir.c_str(); g_activity.assetManager = win_asset_manager();
    g_winApp.activity = &g_activity; g_nativeWindow.hwnd = g_hwnd; g_winApp.window = &g_nativeWindow;
    g_androidApp = &g_winApp; tl_uiGeneration = ++g_uiOwner; g_activityResumed = true; g_hasFocus = true;

    menu_load_settings(g_activity.internalDataPath);
    if (!loadRomFromAssets(g_activity.assetManager)) { MessageBoxW(g_hwnd, L"No se encuentra assets\\normalized.z64 junto al .exe.", L"N64 Recomp", MB_ICONERROR); return 1; }
    if (g_romCopy.size() > 0x33) {
        std::string title((const char*)g_romCopy.data() + 0x20, 20);
        while (!title.empty() && (title.back() == ' ' || title.back() == 0)) title.pop_back();
        if (!title.empty()) SetWindowTextA(g_hwnd, title.c_str());
    }
    rcp_hle_init(); loadSaves(g_activity.internalDataPath); loadCheats(&g_winApp);
    if (!initEgl(&g_nativeWindow, g_egl)) { MessageBoxW(g_hwnd, L"No se pudo crear un contexto OpenGL 3.3.", L"N64 Recomp", MB_ICONERROR); return 1; }
    rcp_hle_gl_lost(); menu_gl_lost(); menu_init(&g_winApp); imgui_menu_init(g_hwnd); applySettings();
    g_stateOp = {}; releaseControllers();
    if (&n64_guest_scheduler && n64_guest_scheduler) { gsched::init(&g_mqMutex, g_rdram); LOGI("Planificador de hilos por prioridad activo"); }
    std::thread(cpuThreadMain).detach(); std::thread(vblankThreadMain).detach(); std::thread(timerThreadMain).detach();
    loadFrameRateSupport(); showFrameRateOption(); applySettings();
    ShowWindow(g_hwnd, show == SW_HIDE ? SW_SHOWNORMAL : show); UpdateWindow(g_hwnd);

    uint32_t f = 0, frameSeq = 0; uint64_t lastDraw = 0; MSG msg{};
    while (!g_quit) {
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) { if (msg.message == WM_QUIT) g_quit = true; TranslateMessage(&msg); DispatchMessageW(&msg); }
        if (g_quit) break;
        if (g_background.load()) { Sleep(30); continue; }
        pollControllers(); autoplayTick(); detectFrameRate();
        static uint64_t s_statusAt = 0;
        if (perfNowNs() - s_statusAt >= 2000000000ull) {
            s_statusAt = perfNowNs();
            // Diagnostico: N64_DUMP=<dir>[,<dir>...] vuelca 96 instrucciones de la RDRAM en esas direcciones (una vez)
            if (const char* dump = std::getenv("N64_DUMP")) {
                static bool s_dumped = false;
                static int s_ticks = 0;
                if (!s_dumped && ++s_ticks >= 3) {
                    s_dumped = true;
                    for (const char* at = dump; *at;) {
                        char* end = nullptr;
                        const uint32_t base = (uint32_t)std::strtoul(at, &end, 16);
                        for (uint32_t i = 0; i < 96; ++i) LOGI("DUMP %08X: %08X", base + i * 4, (uint32_t)n64_mem_read32(g_rdram, base + i * 4));
                        at = (*end == ',') ? end + 1 : end;
                        if (end == at && *at) break;
                    }
                }
            }
            LOGI("STATUS: entry=0x%08X cpuRun=%d fault=%d dma=%u mmio=%u sp=%u draws=%u lastFn=0x%08X lastR=0x%08X lastW=0x%08X",
                 g_entryPoint, (int)g_cpuRunning.load(), (int)g_cpuFaulted.load(), g_dmaCount.load(), g_mmioOps.load(), g_spTasks.load(),
                 rcp_hle_get_draw_calls(), g_lastFuncCall.load(), g_lastMmioRead.load(), g_lastMmioWrite.load());
        }
        const uint64_t idle0 = perfNowNs();
        const uint32_t seq = rcp_hle_wait_frame(frameSeq, 4);
        g_renderPerf.idleNs += perfNowNs() - idle0;
        const bool padChanged = g_padDirty.exchange(false); stateTick();
        if (seq != frameSeq || padChanged || menu_needs_redraw() || perfNowNs() - lastDraw >= (menu_is_open() ? 16666666ull : 50000000ull)) {
            frameSeq = seq; lastDraw = perfNowNs(); renderFrame(g_egl, f++);
        }
        logPerf();
    }
    flushSaves(); g_activityResumed = false; updatePause(); audio_out_close(); menu_pointer_cancel();
    g_androidApp = nullptr; destroyEgl(g_egl); timeEndPeriod(1); TerminateProcess(GetCurrentProcess(), 0);
    return 0;
}
