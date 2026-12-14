#pragma once
#define IMGUI_DEFINE_MATH_OPERATORS
#include "imgui.h"
#include "imgui_impl_win32.h"
#include "imgui_impl_opengl3.h"
#include <wincodec.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

namespace {
bool g_imguiReady = false;
int  g_imTab = 0;          // 0=General, 1=Controles, 2=Giroscopio, 3=Graficos, 4=Trucos
bool g_imTunePage = false; // Sub-pagina Zonas muertas y apuntado
int  g_imCapSlot = -1;
bool g_imCapGyroTrig = false;
bool g_imResetArmed = false;
bool g_imCalibRequested = false;
float g_imSlide = 0.f;     // Animacion suave de deslizamiento lateral (0..1)
GLuint g_imAtlasTex = 0;
int g_imAtlasW = 0, g_imAtlasH = 0;

struct AtlasUv { float u0, v0, u1, v1; };
enum ImIconId { IC_PAUSE = 0, IC_PAD, IC_STATE, IC_EXIT, IC_BACK, IC_SPEAKER, IC_SCREEN, IC_COUNT };
AtlasUv g_imIcons[IC_COUNT]{};

void loadMenuAtlasTex() {
    if (g_imAtlasTex) return;
    const std::string path = win_exe_dir() + "\\assets\\menu_atlas.jpg";
    std::wstring wpath(path.begin(), path.end());
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    IWICImagingFactory* fac = nullptr;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&fac))) || !fac) return;
    IWICBitmapDecoder* dec = nullptr;
    if (SUCCEEDED(fac->CreateDecoderFromFilename(wpath.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &dec)) && dec) {
        IWICBitmapFrameDecode* frame = nullptr;
        if (SUCCEEDED(dec->GetFrame(0, &frame)) && frame) {
            UINT w = 0, h = 0; frame->GetSize(&w, &h);
            IWICFormatConverter* conv = nullptr;
            if (SUCCEEDED(fac->CreateFormatConverter(&conv)) && conv &&
                SUCCEEDED(conv->Initialize(frame, GUID_WICPixelFormat32bppRGBA, WICBitmapDitherTypeNone, nullptr, 0.f, WICBitmapPaletteTypeCustom))) {
                std::vector<uint8_t> rgba((size_t)w * h * 4);
                if (SUCCEEDED(conv->CopyPixels(nullptr, w * 4, (UINT)rgba.size(), rgba.data()))) {
                    // Quitar fondo blanco del JPG del atlas y convertir silueta en icono blanco nitido
                    for (size_t i = 0; i < rgba.size(); i += 4) {
                        uint8_t mn = std::min({ rgba[i], rgba[i+1], rgba[i+2] });
                        uint8_t a = (mn > 225) ? 0 : (mn > 175 ? (uint8_t)((225 - mn) * 5) : 255);
                        rgba[i] = 240; rgba[i+1] = 242; rgba[i+2] = 248; rgba[i+3] = a;
                    }
                    glGenTextures(1, &g_imAtlasTex);
                    glBindTexture(GL_TEXTURE_2D, g_imAtlasTex);
                    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
                    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
                    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, (GLsizei)w, (GLsizei)h, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba.data());
                    g_imAtlasW = (int)w; g_imAtlasH = (int)h;

                    // Coordenadas originales de kPieces en menu_atlas.jpg (1024x1152 base)
                    const float aw = 1024.f, ah = 1152.f;
                    const int rects[IC_COUNT][4] = {
                        { 58, 963, 34, 44 }, { 244, 963, 59, 40 }, { 348, 959, 50, 48 },
                        { 449, 959, 49, 48 }, { 559, 964, 24, 39 }, { 49, 1061, 51, 41 }, { 148, 1058, 53, 47 }
                    };
                    for (int k = 0; k < IC_COUNT; ++k) {
                        g_imIcons[k] = { rects[k][0] / aw, rects[k][1] / ah, (rects[k][0] + rects[k][2]) / aw, (rects[k][1] + rects[k][3]) / ah };
                    }
                }
                conv->Release();
            }
            frame->Release();
        }
        dec->Release();
    }
    fac->Release();
}

void drawAtlasIcon(ImIconId id, float sz) {
    if (!g_imAtlasTex) return;
    const AtlasUv& uv = g_imIcons[id];
    ImGui::Image((ImTextureID)(intptr_t)g_imAtlasTex, ImVec2(sz, sz), ImVec2(uv.u0, uv.v0), ImVec2(uv.u1, uv.v1));
}
void applyOriginalMenuStyle() {
    ImGuiStyle& st = ImGui::GetStyle();
    st.WindowRounding = 0.f;
    st.ChildRounding = 14.f;
    st.FrameRounding = 13.f;
    st.PopupRounding = 12.f;
    st.ScrollbarRounding = 10.f;
    st.GrabRounding = 24.f;
    st.WindowBorderSize = 0.f;
    st.FrameBorderSize = 0.f;
    st.WindowPadding = ImVec2(26.f, 22.f);
    st.FramePadding = ImVec2(14.f, 10.f);
    st.ItemSpacing = ImVec2(10.f, 10.f);

    ImVec4* c = st.Colors;
    c[ImGuiCol_Text]            = ImVec4(1.00f, 1.00f, 1.00f, 1.00f);
    c[ImGuiCol_TextDisabled]    = ImVec4(0.62f, 0.64f, 0.70f, 1.00f);
    c[ImGuiCol_WindowBg]        = ImVec4(0.110f, 0.114f, 0.133f, 0.945f); // 0xF01C1D22 exacto
    c[ImGuiCol_ChildBg]         = ImVec4(0.145f, 0.153f, 0.184f, 0.90f);
    c[ImGuiCol_PopupBg]         = ImVec4(0.13f, 0.14f, 0.17f, 0.98f);
    c[ImGuiCol_Border]          = ImVec4(0.28f, 0.30f, 0.36f, 0.50f);
    c[ImGuiCol_FrameBg]         = ImVec4(0.18f, 0.19f, 0.23f, 1.00f);
    c[ImGuiCol_FrameBgHovered]  = ImVec4(0.24f, 0.26f, 0.32f, 1.00f);
    c[ImGuiCol_FrameBgActive]   = ImVec4(0.20f, 0.47f, 0.85f, 1.00f);
    c[ImGuiCol_Button]          = ImVec4(0.20f, 0.21f, 0.25f, 1.00f);    // Boton gris original
    c[ImGuiCol_ButtonHovered]   = ImVec4(0.27f, 0.29f, 0.35f, 1.00f);
    c[ImGuiCol_ButtonActive]    = ImVec4(0.20f, 0.47f, 0.85f, 1.00f);
    c[ImGuiCol_CheckMark]       = ImVec4(0.24f, 0.85f, 0.54f, 1.00f);
    c[ImGuiCol_SliderGrab]      = ImVec4(0.95f, 0.96f, 0.98f, 1.00f);    // Perilla blanca KNOB
    c[ImGuiCol_SliderGrabActive]= ImVec4(0.28f, 0.62f, 0.96f, 1.00f);
}

void imgui_menu_init(HWND hwnd) {
    if (g_imguiReady) return;
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;

    // Cargar fuente TrueType nitida de Windows para que escale limpia a 720p, 1080p y 4K
    const char* fontPaths[] = {
        "C:\\Windows\\Fonts\\segoeui.ttf",
        "C:\\Windows\\Fonts\\arial.ttf",
        "C:\\Windows\\Fonts\\tahoma.ttf"
    };
    bool fontLoaded = false;
    for (const char* fp : fontPaths) {
        if (GetFileAttributesA(fp) != INVALID_FILE_ATTRIBUTES) {
            io.Fonts->AddFontFromFileTTF(fp, 22.f, nullptr, io.Fonts->GetGlyphRangesDefault());
            fontLoaded = true;
            break;
        }
    }
    if (!fontLoaded) io.Fonts->AddFontDefault();

    applyOriginalMenuStyle();
    ImGui_ImplWin32_Init(hwnd);
    ImGui_ImplOpenGL3_Init("#version 330");
    loadMenuAtlasTex();
    g_imguiReady = true;
}

const char* imPadName(int p) {
    static const char* kNames[PAD_INPUT_COUNT] = {
        "Ninguno", "A / Cruz", "B / Circulo", "X / Cuadrado", "Y / Triangulo",
        "L1 / LB", "R1 / RB", "L2 / LT", "R2 / RT", "Start / Options", "Select / Create",
        "L3", "R3", "Cruceta Arriba", "Cruceta Abajo", "Cruceta Izq.", "Cruceta Der.",
        "Stick Der. Arriba", "Stick Der. Abajo", "Stick Der. Izq.", "Stick Der. Der."
    };
    return (p >= 0 && p < PAD_INPUT_COUNT) ? kNames[p] : "Desconocido";
}

const char* imKeyName(int vk) {
    if (vk <= 0) return "Sin tecla";
    switch (vk) {
        case VK_RETURN: return "Enter"; case VK_SPACE: return "Espacio"; case VK_SHIFT: case VK_LSHIFT: return "Shift";
        case VK_CONTROL: case VK_LCONTROL: return "Ctrl"; case VK_MENU: return "Alt"; case VK_TAB: return "Tab";
        case VK_BACK: return "Retroceso"; case VK_UP: return "Flecha Arriba"; case VK_DOWN: return "Flecha Abajo";
        case VK_LEFT: return "Flecha Izq."; case VK_RIGHT: return "Flecha Der.";
        default: break;
    }
    static char buf[32];
    if ((vk >= '0' && vk <= '9') || (vk >= 'A' && vk <= 'Z')) { std::snprintf(buf, sizeof(buf), "%c", (char)vk); return buf; }
    std::snprintf(buf, sizeof(buf), "Tecla 0x%02X", vk);
    return buf;
}

void notifyImGuiSettingsChanged() {
    menu_save_settings_now();
    applyMenu(MenuAction::SettingsChanged);
}

bool pillButton(const char* label, bool active, float w = 0.f, float h = 0.f) {
    if (active) {
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.18f, 0.48f, 0.88f, 1.00f));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.24f, 0.55f, 0.95f, 1.00f));
    }
    const bool clicked = ImGui::Button(label, ImVec2(w, h));
    if (active) ImGui::PopStyleColor(2);
    return clicked;
}
} // namespace

bool imgui_consume_recalibrate() { if (!g_imCalibRequested) return false; g_imCalibRequested = false; return true; }
bool imgui_is_capturing() { return menu_is_open() && (g_imCapSlot >= 0 || g_imCapGyroTrig); }

bool imgui_try_capture_pad(int padInput) {
    if (!menu_is_open() || padInput <= PAD_NONE || padInput >= PAD_INPUT_COUNT) return false;
    if (g_imCapGyroTrig) {
        MenuSettings& s = menu_settings_mut();
        s.gyroTriggerPad = padInput;
        if (s.gyroMode == 0 || s.gyroMode == 3) s.gyroMode = 2;
        g_imCapGyroTrig = false;
        notifyImGuiSettingsChanged();
        return true;
    }
    if (g_imCapSlot >= 0 && g_imCapSlot < BIND_COUNT) {
        ControlMap& cm = const_cast<ControlMap&>(menu_control_map());
        cm.slots[g_imCapSlot].pad = padInput;
        cm.slots[g_imCapSlot].padAlt = PAD_NONE;
        g_imCapSlot = -1;
        menu_save_controls_now();
        return true;
    }
    return false;
}

bool imgui_try_capture_key(int vkCode) {
    if (!menu_is_open() || vkCode <= 0) return false;
    if (g_imCapGyroTrig) { if (vkCode == VK_ESCAPE) g_imCapGyroTrig = false; return true; }
    if (g_imCapSlot >= 0 && g_imCapSlot < BIND_COUNT) {
        if (vkCode != VK_ESCAPE) {
            ControlMap& cm = const_cast<ControlMap&>(menu_control_map());
            cm.slots[g_imCapSlot].vk = vkCode;
            menu_save_controls_now();
        }
        g_imCapSlot = -1;
        return true;
    }
    return false;
}
void menu_win_imgui_render(int width, int height) {
    if (!g_imguiReady || width <= 0 || height <= 0) return;

    // Restaurar modo de mezcla estandar para evitar el tinte oscuro del motor N64
    glViewport(0, 0, width, height);
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_CULL_FACE);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);

    ImGui_ImplOpenGL3_NewFrame();
    ImGui_ImplWin32_NewFrame();
    ImGui::NewFrame();

    const float sc = std::clamp(height / 1080.f, 0.55f, 2.2f);
    ImGui::GetIO().FontGlobalScale = sc;
    MenuSettings& s = menu_settings_mut();

    // Contador FPS en esquina superior derecha
    if (s.showFps && menu_live_fps() > 0.f) {
        ImGui::SetNextWindowPos(ImVec2((float)width - 18.f * sc, 18.f * sc), ImGuiCond_Always, ImVec2(1.f, 0.f));
        ImGui::SetNextWindowBgAlpha(0.78f);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 14.f * sc);
        ImGui::Begin("##fps_hud", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoInputs);
        ImGui::TextColored(ImVec4(1.0f, 0.82f, 0.34f, 1.0f), "%.0f FPS", menu_live_fps());
        ImGui::End();
        ImGui::PopStyleVar();
    }

    // Animacion suave de deslizamiento lateral (180 ms)
    const float targetSlide = menu_is_open() ? 1.f : 0.f;
    g_imSlide += (targetSlide - g_imSlide) * 0.28f;
    if (std::fabs(targetSlide - g_imSlide) < 0.005f) g_imSlide = targetSlide;

    if (g_imSlide <= 0.001f) {
        g_imCapSlot = -1; g_imCapGyroTrig = false; g_imResetArmed = false; g_imTunePage = false;
        ImGui::SetNextWindowPos(ImVec2(0.f, height * 0.5f), ImGuiCond_Always, ImVec2(0.f, 0.5f));
        ImGui::SetNextWindowBgAlpha(0.65f);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 16.f * sc);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(8.f * sc, 28.f * sc));
        ImGui::Begin("##edge_tab", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoNav);
        if (ImGui::Button(">", ImVec2(26.f * sc, 64.f * sc))) applyMenu(menu_toggle());
        ImGui::End();
        ImGui::PopStyleVar(2);
        ImGui::Render();
        ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
        return;
    }

    const float panelW = std::min((float)width, 900.f * sc);
    const float eased = 1.f - (1.f - g_imSlide) * (1.f - g_imSlide);
    const float panelX = -panelW * (1.f - eased);

    // Sombra oscura sobre el juego detras del panel
    ImGui::GetBackgroundDrawList()->AddRectFilled(ImVec2(0, 0), ImVec2((float)width, (float)height), IM_COL32(0, 0, 0, (int)(115 * eased)));

    ImGui::SetNextWindowPos(ImVec2(panelX, 0.f), ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(panelW, (float)height), ImGuiCond_Always);

    if (ImGui::Begin("##MainSlidePanel", nullptr, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse)) {
        const float innerW = panelW - 52.f * sc;

        // Encabezado original con icono de pausa y boton cerrar/atras arriba a la derecha
        drawAtlasIcon(g_imTunePage ? IC_PAD : IC_PAUSE, 36.f * sc);
        ImGui::SameLine(0.f, 14.f * sc);
        ImGui::SetWindowFontScale(1.30f);
        ImGui::Text("%s", g_imTunePage ? "Zonas muertas y apuntado" : "Pausa");
        ImGui::SetWindowFontScale(1.0f);
        ImGui::SameLine(panelW - 92.f * sc);
        if (pillButton("<", false, 66.f * sc, 50.f * sc)) {
            if (g_imTunePage) g_imTunePage = false;
            else applyMenu(menu_toggle());
        }

        ImGui::Spacing();

        if (!g_imTunePage) {
            // Barra de 5 pestañas en pildora identica a tu diseno original
            const int activeCheats = gameshark::enabledCount();
            char cheatLbl[32];
            if (activeCheats > 0) std::snprintf(cheatLbl, sizeof(cheatLbl), "Trucos (%d)", activeCheats);
            else std::snprintf(cheatLbl, sizeof(cheatLbl), "Trucos");
            const char* tabNames[5] = { "General", "Controles", "Giroscopio", "Gráficos", cheatLbl };
            const float tabW = (innerW - 32.f * sc) / 5.f;
            for (int t = 0; t < 5; ++t) {
                if (t > 0) ImGui::SameLine(0.f, 8.f * sc);
                if (pillButton(tabNames[t], g_imTab == t, tabW, 48.f * sc)) {
                    g_imTab = t; g_imCapSlot = -1; g_imCapGyroTrig = false;
                }
            }
            ImGui::Spacing();
            ImGui::Separator();
            ImGui::Spacing();
        }

        const float footerH = 96.f * sc;
        if (ImGui::BeginChild("##TabBody", ImVec2(0, -footerH), false)) {
            if (!g_imTunePage && g_imTab == 0) {
                // ---------------- GENERAL ----------------
                drawAtlasIcon(IC_STATE, 28.f * sc); ImGui::SameLine(); ImGui::TextDisabled("Estados guardados");
                ImGui::Spacing();
                const float slotW = (innerW - 16.f * sc) / 3.f;
                for (int i = 0; i < 3; ++i) {
                    if (i > 0) ImGui::SameLine(0.f, 8.f * sc);
                    char lbl[32]; std::snprintf(lbl, sizeof(lbl), "Ranura %d", i + 1);
                    if (pillButton(lbl, s.slot == i, slotW, 56.f * sc)) { s.slot = i; notifyImGuiSettingsChanged(); }
                }
                ImGui::Spacing();
                const float halfW = (innerW - 10.f * sc) * 0.5f;
                if (pillButton("Guardar", false, halfW, 56.f * sc)) applyMenu(MenuAction::SaveState);
                ImGui::SameLine(0.f, 10.f * sc);
                if (pillButton("Cargar", false, halfW, 56.f * sc)) applyMenu(MenuAction::LoadState);

                const char* stTxt = menu_status_text();
                ImGui::Spacing();
                if (stTxt && stTxt[0]) ImGui::TextColored(ImVec4(0.24f, 0.85f, 0.54f, 1.f), "%s", stTxt);
                else ImGui::TextDisabled("Ranura %d: %s", s.slot + 1, menu_slot_info_text(s.slot));

                ImGui::Spacing(); ImGui::Separator(); ImGui::Spacing();
                if (ImGui::Checkbox("Rumble Pak (vibración)", &s.rumblePak)) notifyImGuiSettingsChanged();
                ImGui::SameLine(innerW * 0.52f);
                if (ImGui::Checkbox("Expansion Pak (8 MB)", &s.expansionPak)) notifyImGuiSettingsChanged();
                ImGui::TextDisabled("Sin Rumble queda el Controller Pak · se aplica al reiniciar");

                ImGui::Spacing(); ImGui::Separator(); ImGui::Spacing();
                drawAtlasIcon(IC_SPEAKER, 28.f * sc); ImGui::SameLine(); ImGui::TextDisabled("Audio");
                ImGui::Spacing();
                ImGui::SetNextItemWidth(innerW - 90.f * sc);
                if (ImGui::SliderInt("##vol", &s.volume, 0, 100, "")) notifyImGuiSettingsChanged();
                ImGui::SameLine();
                ImGui::Text("%d %%", s.volume);
                ImGui::Spacing();
                ImGui::TextDisabled("Guardado automático por juego (Game ID)");
            } else if (!g_imTunePage && g_imTab == 1) {
                // ---------------- CONTROLES ----------------
                static const char* kSlotNames[BIND_COUNT] = {
                    "Botón A", "Botón B", "Botón Z", "Start", "L", "R",
                    "C-Arriba", "C-Abajo", "C-Izquierda", "C-Derecha",
                    "Cruceta Arriba", "Cruceta Abajo", "Cruceta Izquierda", "Cruceta Derecha"
                };
                const ControlMap& cm = menu_control_map();
                if (ImGui::BeginChild("##CtrlScroll", ImVec2(0, -64.f * sc), false)) {
                    for (int i = 0; i < BIND_COUNT; ++i) {
                        ImGui::PushID(i);
                        ImGui::AlignTextToFramePadding();
                        ImGui::Text("%s", kSlotNames[i]);
                        ImGui::SameLine(innerW * 0.44f);
                        const bool cap = (g_imCapSlot == i);
                        char bLbl[96];
                        if (cap) std::snprintf(bLbl, sizeof(bLbl), "Pulsa botón o tecla...");
                        else std::snprintf(bLbl, sizeof(bLbl), "%s  |  %s", imPadName(cm.slots[i].pad), imKeyName(cm.slots[i].vk));
                        if (pillButton(bLbl, cap, innerW * 0.54f, 46.f * sc)) {
                            g_imCapGyroTrig = false; g_imCapSlot = cap ? -1 : i;
                        }
                        ImGui::PopID();
                    }
                }
                ImGui::EndChild();
                if (pillButton("Restaurar controles por defecto", false, innerW, 50.f * sc)) {
                    g_imCapSlot = -1; menu_reset_controls_now();
                }
            }            else if (g_imTunePage) {
                const char* kAimNames[3] = { "Velocidad (Ratón)", "Puntero Virtual (Wii)", "Inyección 1:1 (RDRAM)" };
                ImGui::AlignTextToFramePadding(); ImGui::Text("Estilo de apuntado Giro");
                ImGui::SameLine(innerW * 0.48f);
                if (pillButton(kAimNames[std::clamp(s.gyroAimStyle, 0, 2)], s.gyroAimStyle > 0, innerW * 0.50f, 54.f * sc)) { s.gyroAimStyle = (s.gyroAimStyle + 1) % 3; notifyImGuiSettingsChanged(); }

                const char* kHorizNames[3] = { "Puntero (Yaw)", "Volante (Roll)", "Combinado" };
                ImGui::AlignTextToFramePadding(); ImGui::Text("Uso / Eje horizontal");
                ImGui::SameLine(innerW * 0.48f);
                if (pillButton(kHorizNames[std::clamp(s.gyroHorizMode, 0, 2)], s.gyroHorizMode > 0, innerW * 0.50f, 54.f * sc)) { s.gyroHorizMode = (s.gyroHorizMode + 1) % 3; notifyImGuiSettingsChanged(); }

                ImGui::AlignTextToFramePadding(); ImGui::Text("Compensar zona muerta Giro");
                ImGui::SameLine(innerW * 0.48f);
                ImGui::SetNextItemWidth(innerW * 0.40f);
                if (ImGui::SliderInt("##dzG", &s.gyroDeadzone, 0, 35, "")) notifyImGuiSettingsChanged();
                ImGui::SameLine(); ImGui::Text("%d %%", s.gyroDeadzone);

                ImGui::AlignTextToFramePadding(); ImGui::Text("Zona muerta Stick Izquierdo");
                ImGui::SameLine(innerW * 0.48f);
                ImGui::SetNextItemWidth(innerW * 0.40f);
                if (ImGui::SliderInt("##dzL", &s.stickLeftDeadzone, 5, 35, "")) notifyImGuiSettingsChanged();
                ImGui::SameLine(); ImGui::Text("%d %%", s.stickLeftDeadzone);

                ImGui::AlignTextToFramePadding(); ImGui::Text("Zona muerta Stick Derecho / C");
                ImGui::SameLine(innerW * 0.48f);
                ImGui::SetNextItemWidth(innerW * 0.40f);
                if (ImGui::SliderInt("##dzR", &s.stickRightDeadzone, 10, 75, "")) notifyImGuiSettingsChanged();
                ImGui::SameLine(); ImGui::Text("%d %%", s.stickRightDeadzone);
                ImGui::Spacing();
                float lRx = 0.f, lRy = 0.f, lOx = 0.f, lOy = 0.f, rRx = 0.f, rRy = 0.f, rOx = 0.f, rOy = 0.f;
                menu_get_stick_telemetry(lRx, lRy, lOx, lOy, rRx, rRy, rOx, rOy);

                if (ImGui::BeginChild("##StickLivePanel", ImVec2(innerW, 168.f * sc), true)) {
                    ImDrawList* dl = ImGui::GetWindowDrawList();
                    const ImVec2 base = ImGui::GetCursorScreenPos();
                    const float halfW = innerW * 0.5f;
                    const float rad = 52.f * sc;

                    auto drawStickBox = [&](float colOffset, const char* title, float rawX, float rawY, float outX, float outY, float dzPct) {
                        const ImVec2 c(base.x + colOffset + rad + 10.f * sc, base.y + rad + 26.f * sc);
                        dl->AddText(ImVec2(base.x + colOffset + 6.f * sc, base.y + 2.f * sc), IM_COL32(210, 215, 225, 255), title);
                        dl->AddCircleFilled(c, rad, IM_COL32(24, 27, 35, 255), 44);
                        dl->AddCircle(c, rad, IM_COL32(85, 95, 120, 220), 44, 1.8f);
                        // Anillo dinamico de zona muerta
                        const float dzRad = rad * std::clamp(dzPct / 100.f, 0.02f, 0.95f);
                        dl->AddCircleFilled(c, dzRad, IM_COL32(55, 130, 230, 38), 36);
                        dl->AddCircle(c, dzRad, IM_COL32(70, 155, 255, 190), 36, 1.5f);
                        dl->AddLine(ImVec2(c.x - rad + 4.f, c.y), ImVec2(c.x + rad - 4.f, c.y), IM_COL32(255, 255, 255, 50), 1.f);
                        dl->AddLine(ImVec2(c.x, c.y - rad + 4.f), ImVec2(c.x, c.y + rad - 4.f), IM_COL32(255, 255, 255, 50), 1.f);

                        // Punto fisico crudo (gris) y punto filtrado que recibe el juego (verde)
                        const ImVec2 pRaw(c.x + std::clamp(rawX, -1.f, 1.f) * rad, c.y - std::clamp(rawY, -1.f, 1.f) * rad);
                        const ImVec2 pOut(c.x + std::clamp(outX, -1.f, 1.f) * rad, c.y - std::clamp(outY, -1.f, 1.f) * rad);
                        dl->AddCircleFilled(pRaw, 5.f * sc, IM_COL32(160, 165, 180, 180), 16);
                        dl->AddCircleFilled(pOut, 6.5f * sc, IM_COL32(57, 217, 138, 255), 20);

                        char info[64];
                        std::snprintf(info, sizeof(info), "Mando: %.2f, %.2f\nJuego: %.2f, %.2f", rawX, rawY, outX, outY);
                        dl->AddText(ImVec2(c.x + rad + 12.f * sc, c.y - 18.f * sc), IM_COL32(225, 230, 240, 255), info);
                    };

                    drawStickBox(0.f, "Stick Izquierdo (N64)", lRx, lRy, lOx, lOy, (float)s.stickLeftDeadzone);
                    drawStickBox(halfW, "Stick Derecho (Botones C)", rRx, rRy, rOx, rOy, (float)s.stickRightDeadzone);
                }
                ImGui::EndChild();
            } else if (g_imTab == 2) {
                drawAtlasIcon(IC_PAD, 28.f * sc); ImGui::SameLine(); ImGui::TextDisabled("Giroscopio DualSense PS5");
                ImGui::Spacing();
                const char* kModes[4] = { "Desactivado", "Mantener botón", "Toggle (Botón)", "Siempre activo" };
                ImGui::AlignTextToFramePadding(); ImGui::Text("Modo de activación");
                ImGui::SameLine(innerW * 0.54f);
                if (pillButton(kModes[std::clamp(s.gyroMode, 0, 3)], s.gyroMode > 0, innerW * 0.44f, 46.f * sc)) { s.gyroMode = (s.gyroMode + 1) % 4; notifyImGuiSettingsChanged(); }

                ImGui::AlignTextToFramePadding(); ImGui::Text("Botón activador");
                ImGui::SameLine(innerW * 0.54f);
                if (pillButton(g_imCapGyroTrig ? "Pulsa botón..." : imPadName(s.gyroTriggerPad), g_imCapGyroTrig || s.gyroMode == 1 || s.gyroMode == 2, innerW * 0.44f, 46.f * sc)) { g_imCapSlot = -1; g_imCapGyroTrig = !g_imCapGyroTrig; }

                ImGui::AlignTextToFramePadding(); ImGui::Text("Sensibilidad");
                ImGui::SameLine(innerW * 0.46f);
                ImGui::SetNextItemWidth(innerW * 0.42f);
                if (ImGui::SliderInt("##gyroSens", &s.gyroSensitivity, 10, 250, "")) notifyImGuiSettingsChanged();
                ImGui::SameLine(); ImGui::Text("%d %%", s.gyroSensitivity);

                ImGui::AlignTextToFramePadding(); ImGui::Text("Controla (Destino)");
                ImGui::SameLine(innerW * 0.54f);
                if (pillButton(s.gyroTarget == 1 ? "Botones C" : "Stick Analógico", s.gyroMode > 0, innerW * 0.44f, 46.f * sc)) { s.gyroTarget = (s.gyroTarget == 1) ? 0 : 1; notifyImGuiSettingsChanged(); }

                ImGui::AlignTextToFramePadding(); ImGui::Text("Eje vertical (Y)");
                ImGui::SameLine(innerW * 0.54f);
                if (pillButton(s.gyroInvertY ? "Invertido" : "Normal", s.gyroInvertY, innerW * 0.44f, 46.f * sc)) { s.gyroInvertY = !s.gyroInvertY; notifyImGuiSettingsChanged(); }

                float gx = 0.f, gy = 0.f, noise = 0.f, calProg = 0.f;
                menu_get_gyro_telemetry(gx, gy, noise, calProg);
                static float s_visX = 0.f, s_visY = 0.f, s_visProg = 0.f;
                s_visX += (gx - s_visX) * 0.35f; s_visY += (gy - s_visY) * 0.35f;
                if (calProg > 0.f && calProg < 1.f) s_visProg += (calProg - s_visProg) * 0.25f; else s_visProg = calProg;

                ImGui::Spacing();
                if (ImGui::BeginChild("##GyroLiveBox", ImVec2(innerW, 92.f * sc), true)) {
                    ImDrawList* dl = ImGui::GetWindowDrawList();
                    const ImVec2 p0 = ImGui::GetCursorScreenPos();
                    const float rad = 34.f * sc;
                    const ImVec2 c(p0.x + rad + 6.f * sc, p0.y + rad + 2.f * sc);
                    dl->AddCircleFilled(c, rad, IM_COL32(28, 31, 40, 255), 40);
                    dl->AddCircle(c, rad, IM_COL32(85, 95, 120, 220), 40, 1.8f);
                    dl->AddLine(ImVec2(c.x - rad + 4.f, c.y), ImVec2(c.x + rad - 4.f, c.y), IM_COL32(255, 255, 255, 65), 1.f);
                    dl->AddLine(ImVec2(c.x, c.y - rad + 4.f), ImVec2(c.x, c.y + rad - 4.f), IM_COL32(255, 255, 255, 65), 1.f);
                    const float maxR = rad - 6.f * sc;
                    const ImVec2 dot(c.x + std::clamp(s_visX * maxR * 1.4f, -maxR, maxR), c.y - std::clamp(s_visY * maxR * 1.4f, -maxR, maxR));
                    const ImU32 dotCol = (noise < 0.015f) ? IM_COL32(57, 217, 138, 255) : (noise < 0.05f ? IM_COL32(245, 166, 35, 255) : IM_COL32(255, 90, 95, 255));
                    dl->AddCircleFilled(dot, 6.5f * sc, dotCol, 20);
                    ImGui::SetCursorPosX(rad * 2.f + 26.f * sc);
                    ImGui::BeginGroup();
                    ImGui::Text("Ruido sensor: %.4f rad/s  (%s)", noise, noise < 0.015f ? "Quieto / Estable" : "En movimiento");
                    if (s_visProg > 0.f && s_visProg < 1.f) ImGui::ProgressBar(s_visProg, ImVec2(-1.f, 22.f * sc), "Calibrando (3 seg)... deja el mando quieto");
                    else ImGui::TextDisabled("%s", s.gyroCalibrated ? "Estado: Calibrado y guardado" : "Consejo: Apoya el mando y pulsa Calibrar");
                    ImGui::EndGroup();
                }
                ImGui::EndChild();
                ImGui::Spacing();
                if (pillButton((s_visProg > 0.f && s_visProg < 1.f) ? "Calibrando..." : "Calibrar y centrar (3 segundos)", false, innerW, 50.f * sc)) g_imCalibRequested = true;
                if (pillButton("Zonas muertas y estilo de apuntado...", s.gyroAimStyle > 0 || s.gyroHorizMode > 0, innerW, 50.f * sc)) g_imTunePage = true;
            }            else if (!g_imTunePage && g_imTab == 3) {
                drawAtlasIcon(IC_SCREEN, 28.f * sc); ImGui::SameLine(); ImGui::TextDisabled("Vídeo");
                ImGui::Spacing();
                ImGui::AlignTextToFramePadding(); ImGui::Text("Relación de aspecto");
                ImGui::SameLine(innerW * 0.64f);
                if (pillButton(s.fullScreen ? "Completa" : "4:3", s.fullScreen, innerW * 0.34f, 52.f * sc)) { s.fullScreen = !s.fullScreen; notifyImGuiSettingsChanged(); }

                ImGui::AlignTextToFramePadding(); ImGui::Text("Límite de FPS");
                ImGui::SameLine(innerW * 0.64f);
                if (pillButton(s.fpsLimit >= 60 ? "60 FPS" : "Nativo", s.fpsLimit >= 60, innerW * 0.34f, 52.f * sc)) { s.fpsLimit = (s.fpsLimit >= 60) ? 0 : 60; notifyImGuiSettingsChanged(); }

                char resBuf[48];
                if (s.renderScale == 1) std::snprintf(resBuf, sizeof(resBuf), "1x (320x240)");
                else if (s.renderScale == 12) std::snprintf(resBuf, sizeof(resBuf), "4K+ (3840x2880)");
                else std::snprintf(resBuf, sizeof(resBuf), "%dx (%dx%d)", s.renderScale, 320 * s.renderScale, 240 * s.renderScale);
                ImGui::AlignTextToFramePadding(); ImGui::Text("Resolución interna");
                ImGui::SameLine(innerW * 0.64f);
                if (pillButton(resBuf, s.renderScale > 1, innerW * 0.34f, 52.f * sc)) {
                    const int vals[7] = { 1, 2, 3, 4, 6, 8, 12 };
                    int idx = 0; for (int i = 0; i < 7; ++i) if (vals[i] == s.renderScale) idx = i;
                    s.renderScale = vals[(idx + 1) % 7]; notifyImGuiSettingsChanged();
                }

                char msaaBuf[24]; std::snprintf(msaaBuf, sizeof(msaaBuf), s.msaaSamples == 0 ? "Off" : "%dx", s.msaaSamples);
                ImGui::AlignTextToFramePadding(); ImGui::Text("Suavizado MSAA");
                ImGui::SameLine(innerW * 0.64f);
                if (pillButton(msaaBuf, s.msaaSamples > 0, innerW * 0.34f, 52.f * sc)) { s.msaaSamples = (s.msaaSamples == 0) ? 2 : (s.msaaSamples == 2 ? 4 : 0); notifyImGuiSettingsChanged(); }

                ImGui::AlignTextToFramePadding(); ImGui::Text("Caché de shaders");
                ImGui::SameLine(innerW * 0.64f);
                if (pillButton(s.shaderCache ? "Activada" : "Desactivada", s.shaderCache, innerW * 0.34f, 52.f * sc)) { s.shaderCache = !s.shaderCache; notifyImGuiSettingsChanged(); }

                ImGui::AlignTextToFramePadding(); ImGui::Text("Contador de FPS");
                ImGui::SameLine(innerW * 0.64f);
                if (pillButton(s.showFps ? "Activado" : "Desactivado", s.showFps, innerW * 0.34f, 52.f * sc)) { s.showFps = !s.showFps; notifyImGuiSettingsChanged(); }
            } else if (!g_imTunePage && g_imTab == 4) {
                const int nCheats = gameshark::count();
                if (nCheats == 0) ImGui::TextDisabled("No hay trucos disponibles para este juego.");
                else {
                    if (ImGui::BeginChild("##CheatsScroll", ImVec2(0, -64.f * sc), false)) {
                        for (int i = 0; i < nCheats; ++i) {
                            const bool en = gameshark::enabled(i);
                            if (pillButton(gameshark::at(i).name.c_str(), en, innerW, 50.f * sc)) gameshark::setEnabled(i, !en);
                        }
                    }
                    ImGui::EndChild();
                    if (pillButton("Desactivar todos", false, innerW, 50.f * sc)) { for (int i = 0; i < nCheats; ++i) gameshark::setEnabled(i, false); }
                }
            }
        }
        ImGui::EndChild();

        const float botW = (innerW - 12.f * sc) * 0.5f;
        if (pillButton("Reanudar", false, botW, 62.f * sc)) applyMenu(menu_toggle());
        ImGui::SameLine(0.f, 12.f * sc);
        if (pillButton(g_imResetArmed ? "¿Reiniciar? Toca otra vez" : "Reiniciar", g_imResetArmed, botW, 62.f * sc)) {
            if (g_imResetArmed) { g_imResetArmed = false; applyMenu(MenuAction::Reset); } else g_imResetArmed = true;
        }
    }
    ImGui::End();
    ImGui::Render();
    ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
}