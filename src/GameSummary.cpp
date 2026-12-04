#define NOMINMAX
#include "GameSummary.h"
#include "Localization.h"

#include <algorithm>
#include <cstdio>
#include <cstring>

namespace
{
    ImVec4 color(unsigned hex, float alpha = 1.0f)
    {
        return ImVec4(((hex >> 16) & 0xFFu) / 255.0f, ((hex >> 8) & 0xFFu) / 255.0f, (hex & 0xFFu) / 255.0f, alpha);
    }

    const ImVec4 kYellow = color(0xF2B91E);
    const ImVec4 kGreen = color(0x4CD06A);
    const ImVec4 kRed = color(0xFF6B6B);
    const ImVec4 kOrange = color(0xFF9F43);
    const ImVec4 kBlue = color(0x5AA8FF);

    void bigText(const char* text, float factor, const ImVec4& tint)
    {
        ImGui::PushFont(nullptr, ImGui::GetStyle().FontSizeBase * factor);
        ImGui::TextColored(tint, "%s", text);
        ImGui::PopFont();
    }

    void wrapped(const ImVec4& tint, const std::string& text)
    {
        ImGui::PushStyleColor(ImGuiCol_Text, tint);
        ImGui::TextWrapped("%s", text.c_str());
        ImGui::PopStyleColor();
    }

    std::string withThousands(size_t value)
    {
        std::string text = std::to_string(value);
        const char* separator = currentLanguage() == Language::English ? "," : ".";
        for (int at = static_cast<int>(text.size()) - 3; at > 0; at -= 3) text.insert(static_cast<size_t>(at), separator);
        return text;
    }

    const char* regionName(const std::string& gameId)
    {
        switch (gameId.size() >= 4 ? gameId[3] : '?')
        {
            case 'E': return "América (NTSC)";
            case 'J': return "Japón (NTSC)";
            case 'P': return "Europa (PAL)";
            case 'D': return "Alemania (PAL)";
            case 'F': return "Francia (PAL)";
            case 'S': return "España (PAL)";
            case 'I': return "Italia (PAL)";
            case 'U': return "Australia (PAL)";
            case 'B': return "Brasil";
            case 'A': return "Todas las regiones";
            default: return "Región desconocida";
        }
    }

    // Recuadro con un dato grande y su nombre debajo
    void metric(const char* id, const char* label, const std::string& value, const std::string& note, float width)
    {
        const float height = ImGui::GetTextLineHeightWithSpacing() * 4.0f + 6.0f;
        ImGui::BeginChild(id, ImVec2(width, height), ImGuiChildFlags_Borders, ImGuiWindowFlags_NoScrollbar);
        ImGui::TextDisabled("%s", label);
        bigText(value.c_str(), 1.7f, ImGui::GetStyle().Colors[ImGuiCol_Text]);
        if (!note.empty()) ImGui::TextDisabled("%s", note.c_str());
        ImGui::EndChild();
    }

    void drawLogo(const StudioState& state, float side)
    {
        if (state.gameLogo)
        {
            ImGui::Image((ImTextureID)(intptr_t)state.gameLogo, ImVec2(side, side));
            return;
        }
        // Sin imagen en assets/game_logos: un cartucho con el Game ID
        const ImVec2 at = ImGui::GetCursorScreenPos();
        ImGui::Dummy(ImVec2(side, side));
        ImDrawList* draw = ImGui::GetWindowDrawList();
        draw->AddRectFilled(at, ImVec2(at.x + side, at.y + side), ImGui::GetColorU32(color(0x222428)));
        draw->AddRect(at, ImVec2(at.x + side, at.y + side), ImGui::GetColorU32(color(0x575C66)), 0.0f, 0, 3.0f);
        const char* id = state.header.gameId.c_str();
        const ImVec2 size = ImGui::CalcTextSize(id);
        draw->AddText(ImVec2(at.x + (side - size.x) * 0.5f, at.y + side * 0.5f - size.y), ImGui::GetColorU32(kYellow), id);
        const char* hint = T("sin logo");
        const ImVec2 hintSize = ImGui::CalcTextSize(hint);
        draw->AddText(ImVec2(at.x + (side - hintSize.x) * 0.5f, at.y + side * 0.5f + 4.0f),
                      ImGui::GetColorU32(ImGuiCol_TextDisabled), hint);
    }

    // Casilla de un parche, con lo que checkModPatches haya anotado de el
    void drawPatch(StudioState& state, size_t index)
    {
        const ModPatch& patch = state.patches[index];
        const ImVec4 dim = ImGui::GetStyle().Colors[ImGuiCol_TextDisabled];
        bool marked = state.selected[index] != 0;
        const std::string label = patch.file + "##patch" + std::to_string(index);
        if (ImGui::Checkbox(label.c_str(), &marked)) state.selected[index] = marked ? 1 : 0;
        ImGui::SetItemTooltip("%s", patch.file.c_str());
        ImGui::Indent();
        for (const std::string& twin : patch.twins) wrapped(dim, T("Incluye " + twin + " (mismo resultado)"));
        if (!patch.warning.empty()) wrapped(kOrange, T(patch.warning));
        if (!patch.problem.empty()) wrapped(dim, T(patch.problem));
        ImGui::Unindent();
    }

    // Una columna de la lista de mods
    void drawModColumn(StudioState& state, const char* type, const char* title, float width, float height)
    {
        ImGui::BeginChild(title, ImVec2(width, height), ImGuiChildFlags_Borders, ImGuiWindowFlags_HorizontalScrollbar);
        const auto count = std::count_if(state.mods.begin(), state.mods.end(), [&](const ModEntry& m) { return m.type == type; });
        ImGui::TextColored(kYellow, "%s (%d)", T(title), static_cast<int>(count));
        ImGui::Separator();
        // La columna admite desplazamiento lateral por los nombres de archivo largos: los textos se ajustan a lo que se ve
        ImGui::PushTextWrapPos(ImGui::GetWindowWidth() - 24.0f);
        if (!count)
        {
            wrapped(ImGui::GetStyle().Colors[ImGuiCol_TextDisabled],
                    T("No hay ninguno en mods/" + state.header.gameId + "/" + type + "."));
        }
        const bool cheats = std::strcmp(type, "Trucos") == 0; const bool textures = std::strcmp(type, "Texturas") == 0;
        for (size_t m = 0; m < state.mods.size(); ++m)
        {
            const ModEntry& mod = state.mods[m];
            if (mod.type != type) continue;
            ImGui::PushID(static_cast<int>(m));
            wrapped(kBlue, mod.name);
            if (!mod.language.empty()) ImGui::TextDisabled("%s", T("Idioma: " + mod.language));
            if (textures)
            {
                auto it = std::find(state.selectedTextures.begin(), state.selectedTextures.end(), mod.name);
                bool checked = (it != state.selectedTextures.end());
                if (ImGui::Checkbox(("Incluir en el port##tex_" + mod.name).c_str(), &checked))
                {
                    if (checked && it == state.selectedTextures.end()) state.selectedTextures.push_back(mod.name);
                    else if (!checked && it != state.selectedTextures.end()) state.selectedTextures.erase(it);
                }
            }
            else if (cheats)
            {
                const std::string summary = std::to_string(mod.cheats.size()) + (mod.cheats.size() == 1 ? " truco" : " trucos") +
                    (mod.unsupportedCheats ? " (" + std::to_string(mod.unsupportedCheats) + " no admitidos)" : std::string());
                if (mod.cheats.empty()) ImGui::TextDisabled("%s", T(summary));
                else if (ImGui::TreeNode("list", "%s", T(summary)))
                {
                    for (const std::string& name : mod.cheats) ImGui::BulletText("%s", name.c_str());
                    ImGui::TreePop();
                }
            }
            else
            {
                // Primero los que sirven; los demas quedan plegados, con el motivo
                std::vector<size_t> usable, unusable;
                for (size_t i = 0; i < state.patches.size(); ++i)
                    if (state.patches[i].type == type && state.patches[i].mod == mod.name)
                        (state.patches[i].problem.empty() ? usable : unusable).push_back(i);
                for (const size_t i : usable) drawPatch(state, i);
                if (usable.empty() && unusable.empty()) ImGui::TextDisabled("%s", T("Sin parche .bps / .ips / .xdelta"));
                else if (usable.empty()) wrapped(kOrange, T("Ninguno de sus parches sirve para esta ROM."));
                if (!unusable.empty() && ImGui::TreeNode("other", "%s", T("No sirven para esta ROM (" + std::to_string(unusable.size()) + ")")))
                {
                    for (const size_t i : unusable) drawPatch(state, i);
                    ImGui::TreePop();
                }
            }
            ImGui::Spacing();
            ImGui::PopID();
        }
        ImGui::PopTextWrapPos();
        ImGui::EndChild();
    }
}

bool drawPipeline(const StudioState& state, const TaskRunner& task)
{
    static const char* const names[StageCount] = { "ROM", "Mods", "Código C", "Proyecto Android", "APK" };
    static const char* const stateNames[] = { "Pendiente", "En curso...", "Listo", "Error", "Cancelado" };
    const ImVec4 tints[] = { color(0x8B909A), kYellow, kGreen, kRed, kOrange };

    const float spacing = ImGui::GetStyle().ItemSpacing.x;
    const float width = (ImGui::GetContentRegionAvail().x - spacing * (StageCount - 1)) / StageCount;
    const float height = ImGui::GetTextLineHeight() * 2.0f + 14.0f;
    ImDrawList* draw = ImGui::GetWindowDrawList();
    for (int i = 0; i < StageCount; ++i)
    {
        if (i) ImGui::SameLine();
        const ImVec2 at = ImGui::GetCursorScreenPos();
        ImGui::Dummy(ImVec2(width, height));
        const int s = static_cast<int>(state.stages[i]);
        const ImVec2 end(at.x + width, at.y + height);
        draw->AddRectFilled(at, end, ImGui::GetColorU32(color(0x222428)));
        draw->AddRectFilled(at, ImVec2(at.x + 6.0f, end.y), ImGui::GetColorU32(tints[s]));
        draw->AddRect(at, end, ImGui::GetColorU32(state.stages[i] == StageState::Running ? kYellow : color(0x151619)), 0.0f, 0, 2.0f);
        char title[64];
        std::snprintf(title, sizeof(title), "%d. %s", i + 1, T(names[i]));
        const char* status = T(i == StageMods && state.stages[i] == StageState::Pending ? "Opcional" : stateNames[s]);
        draw->PushClipRect(at, end, true);
        draw->AddText(ImVec2(at.x + 14.0f, at.y + 5.0f), ImGui::GetColorU32(ImGuiCol_Text), title);
        draw->AddText(ImVec2(at.x + 14.0f, at.y + 7.0f + ImGui::GetTextLineHeight()), ImGui::GetColorU32(tints[s]), status);
        draw->PopClipRect();
    }

    bool cancel = false;
    const float buttonWidth = 130.0f;
    const float barWidth = ImGui::GetContentRegionAvail().x - buttonWidth - spacing;
    const float barHeight = ImGui::GetFrameHeight() + 4.0f;
    char label[512];
    float fraction = 0.0f;
    if (task.busy())
    {
        fraction = task.progress().fraction();
        const std::string step = T(task.cancelling() ? std::string("Cancelando...") : task.progress().text());
        const int seconds = task.seconds();
        std::snprintf(label, sizeof(label), "%s - %s  |  %d %%  |  %d:%02d", T(task.title()), step.c_str(),
                      static_cast<int>(fraction * 100.0f), seconds / 60, seconds % 60);
    }
    else std::snprintf(label, sizeof(label), "%s", T("Sin tareas en curso"));

    ImGui::PushStyleColor(ImGuiCol_PlotHistogram, color(0x1D8139));
    ImGui::ProgressBar(fraction, ImVec2(barWidth, barHeight), "");
    ImGui::PopStyleColor();
    // El texto va centrado sobre toda la barra, no pegado al final de lo avanzado
    const ImVec2 min = ImGui::GetItemRectMin(), max = ImGui::GetItemRectMax();
    const ImVec2 size = ImGui::CalcTextSize(label);
    draw->PushClipRect(min, max, true);
    draw->AddText(ImVec2(min.x + std::max(8.0f, (max.x - min.x - size.x) * 0.5f), min.y + (max.y - min.y - size.y) * 0.5f),
                  ImGui::GetColorU32(task.busy() ? ImGuiCol_Text : ImGuiCol_TextDisabled), label);
    draw->PopClipRect();
    ImGui::SameLine();
    ImGui::BeginDisabled(!task.busy() || task.cancelling());
    pushN64Button(N64Button::Red);
    cancel = ImGui::Button(L("Cancelar").c_str(), ImVec2(buttonWidth, barHeight));
    ImGui::PopStyleColor(3);
    ImGui::EndDisabled();
    return cancel;
}

bool drawNotice(const Notice& notice)
{
    if (notice.kind == Notice::None) return false;
    const ImVec4 tint = notice.kind == Notice::Success ? kGreen : notice.kind == Notice::Error ? kRed
                      : notice.kind == Notice::Warning ? kOrange : kBlue;
    ImGui::PushStyleColor(ImGuiCol_Border, tint);
    ImGui::BeginChild("Notice", ImVec2(0, 0), ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY);
    ImGui::PopStyleColor();
    wrapped(tint, T(notice.title));
    if (!notice.detail.empty()) ImGui::TextWrapped("%s", T(notice.detail));
    bool showLog = false;
    if (notice.kind == Notice::Error || notice.kind == Notice::Warning) showLog = ImGui::Button(L("Ver registro técnico").c_str());
    ImGui::EndChild();
    return showLog;
}

SummaryAction drawSummary(StudioState& state, bool busy)
{
    SummaryAction action = SummaryAction::None;
    if (drawNotice(state.notice)) action = SummaryAction::ShowLog;
    if (!state.apkPath.empty() && state.stages[StageApk] == StageState::Done)
    {
        pushN64Button(N64Button::Blue);
        const bool isExe = state.apkPath.size() > 4 && state.apkPath.compare(state.apkPath.size() - 4, 4, ".exe") == 0;
        if (ImGui::Button(L(isExe ? "Abrir la carpeta del .exe" : "Abrir la carpeta del APK").c_str())) action = SummaryAction::OpenApkFolder;
        ImGui::PopStyleColor(3);
    }

    const RomHeader& h = state.header;
    const float side = 190.0f;
    drawLogo(state, side);
    ImGui::SameLine(0.0f, 16.0f);
    ImGui::BeginGroup();
    bigText(h.title.c_str(), 2.0f, kYellow);
    char line[256];
    std::snprintf(line, sizeof(line), "%s  |  %s  |  %.0f MB", T(regionName(h.gameId)), h.format.c_str(),
                  static_cast<double>(h.size) / (1024.0 * 1024.0));
    ImGui::TextDisabled("%s", line);
    ImGui::Spacing();
    const float spacing = ImGui::GetStyle().ItemSpacing.x;
    const float tile = std::max(120.0f, (ImGui::GetContentRegionAvail().x - spacing * 3.0f) / 4.0f);
    char crc[32];
    std::snprintf(crc, sizeof(crc), "CRC %08X", h.crc1);
    metric("m_id", "Game ID", h.gameId, crc, tile);
    ImGui::SameLine();
    metric("m_cic", T("Chip CIC"), h.cic ? std::to_string(h.cic) : std::string("?"), T(h.cic ? "detectado" : "no reconocido"), tile);
    ImGui::SameLine();
    metric("m_found", T("Funciones detectadas"), withThousands(state.detected), T("en el análisis"), tile);
    ImGui::SameLine();
    std::string value = "-", note = "sin recompilar";
    if (state.recompiled.functions)
    {
        value = withThousands(state.recompiled.compiled);
        const size_t missing = state.recompiled.functions - state.recompiled.compiled;
        char text[96];
        if (!missing) std::snprintf(text, sizeof(text), "de %s: todas", withThousands(state.recompiled.functions).c_str());
        else std::snprintf(text, sizeof(text), "de %s (%.1f %%)", withThousands(state.recompiled.functions).c_str(),
                           100.0 * static_cast<double>(state.recompiled.compiled) / static_cast<double>(state.recompiled.functions));
        note = text;
    }
    if (state.coverage.total())  // ya exportado: lo que el APK cubre de lo que el juego puede llamar
    {
        char percent[32];
        std::snprintf(percent, sizeof(percent), "%.2f", 100.0 * static_cast<double>(state.coverage.total() - state.coverage.empty) /
                                                          static_cast<double>(state.coverage.total()));
        note = std::string(percent) + " % en el APK";
    }
    metric("m_done", T("Funciones compiladas"), value, T(note), tile);
    ImGui::EndGroup();

    ImGui::Spacing();
    ImGui::TextColored(kYellow, "%s", T("MODS DISPONIBLES EN mods/" + h.gameId + "/"));
    if (!state.applied.empty())
    {
        ImGui::SameLine();
        ImGui::TextColored(kGreen, "%s", T("  Usando una copia con " + std::to_string(state.applied.size()) + " parche(s) aplicados"));
        if (ImGui::IsItemHovered())
        {
            ImGui::BeginTooltip();
            for (const std::string& name : state.applied) ImGui::BulletText("%s", name.c_str());
            ImGui::EndTooltip();
        }
    }
    ImGui::Separator();
    const float footer = ImGui::GetFrameHeightWithSpacing() * 2.0f + 8.0f;
    const float height = std::max(190.0f, ImGui::GetContentRegionAvail().y - footer);
    const float column = (ImGui::GetContentRegionAvail().x - spacing * 3.0f) / 4.0f;
    ImGui::BeginDisabled(busy);
    ImGui::PushID(h.gameId.c_str());  // otro juego empieza con las listas arriba y plegadas
    drawModColumn(state, "Traducciones", "TRADUCCIONES", column, height);
    ImGui::SameLine();
    drawModColumn(state, "Hacks", "HACKS", column, height);
    ImGui::SameLine();
    drawModColumn(state, "Trucos", "TRUCOS", column, height);
    ImGui::SameLine();
    drawModColumn(state, "Texturas", "TEXTURAS HD", column, height);
    ImGui::PopID();

    const int marked = static_cast<int>(std::count(state.selected.begin(), state.selected.end(), 1));
    ImGui::BeginDisabled(!marked);
    pushN64Button(N64Button::Green);
    const std::string apply = std::string(T("Aplicar parches marcados (" + std::to_string(marked) + ") y analizar")) + "###apply";
    if (ImGui::Button(apply.c_str(), ImVec2(column * 1.5f, 0))) action = SummaryAction::ApplyPatches;
    ImGui::PopStyleColor(3);
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::BeginDisabled(state.applied.empty());
    pushN64Button(N64Button::Blue);
    if (ImGui::Button(L("Volver a la ROM original").c_str(), ImVec2(column, 0))) action = SummaryAction::RestoreRom;
    ImGui::PopStyleColor(3);
    ImGui::EndDisabled();
    ImGui::EndDisabled();
    ImGui::TextDisabled("%s", T("Los parches se aplican a una copia temporal. Los trucos van dentro del APK y se activan desde el menú del juego."));
    return action;
}

bool drawToolWarning(const std::vector<ToolStatus>& tools, bool checking)
{
    const bool missing = std::any_of(tools.begin(), tools.end(), [](const ToolStatus& t) { return !t.ok; });
    if (!missing) return false;
    ImGui::PushStyleColor(ImGuiCol_Border, kOrange);
    ImGui::BeginChild("ToolWarning", ImVec2(0, 0), ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY);
    ImGui::PopStyleColor();
    ImGui::TextColored(kOrange, "%s", T("Faltan herramientas: puedes analizar ROMs, pero alguna etapa fallará hasta instalarlas."));
    for (const ToolStatus& t : tools)
    {
        if (t.ok) continue;
        ImGui::Bullet();
        ImGui::TextWrapped("%s: %s. %s", T(t.name), T(t.detail), T(t.help));
    }
    ImGui::BeginDisabled(checking);
    const bool again = ImGui::Button(L("Volver a comprobar").c_str());
    ImGui::EndDisabled();
    ImGui::EndChild();
    return again;
}

void drawToolList(const std::vector<ToolStatus>& tools, bool checking)
{
    if (tools.empty())
    {
        ImGui::TextDisabled("%s", T(checking ? "Comprobando..." : "Sin comprobar"));
        return;
    }
    for (const ToolStatus& t : tools)
    {
        ImGui::TextColored(t.ok ? kGreen : kRed, "%s", T(t.ok ? "[ OK ]" : "[FALTA]"));
        ImGui::SameLine();
        ImGui::TextUnformatted(T(t.name));
        ImGui::SetItemTooltip("%s", T(t.detail));
    }
}
