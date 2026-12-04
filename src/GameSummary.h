// Vista principal del programa: estado de las etapas, resumen del juego cargado, sus mods y las herramientas
#pragma once

#include <string>
#include <vector>

#include "AndroidExporter.h"
#include "RecompilerEngine.h"
#include "RomAnalyzer.h"
#include "RomPatcher.h"
#include "TaskRunner.h"
#include "ToolchainCheck.h"
#include "imgui.h"

struct ID3D11ShaderResourceView;

// Colores de los botones del tema (definidos en main.cpp). Blue: elegir y exportar. Green: analizar y recompilar.
// Red: compilar el APK y cancelar. Pareja de PopStyleColor(3)
enum class N64Button { Blue, Green, Red };
void pushN64Button(N64Button kind);

enum StageId { StageRom, StageMods, StageRecompile, StageExport, StageApk, StageCount };
enum class StageState { Pending, Running, Done, Failed, Cancelled };

// Resultado de la ultima accion, en lenguaje llano (los detalles quedan en el registro tecnico)
struct Notice
{
    enum Kind { None, Info, Success, Warning, Error };
    Kind kind = None;
    std::string title, detail;
};

struct StudioState
{
    bool loaded = false;
    RomHeader header{};
    size_t detected = 0;                  // funciones halladas por el analisis
    ExportCoverage coverage;              // total() == 0: aun sin exportar
    RecompilerEngine::Stats recompiled;   // functions == 0: aun sin recompilar
    ID3D11ShaderResourceView* gameLogo = nullptr;
    std::vector<ModEntry> mods;
    std::vector<ModPatch> patches;
    std::vector<char> selected;           // parches marcados (paralelo a `patches`)
    std::vector<std::string> applied;     // parches de la copia cargada
    std::vector<std::string> selectedTextures; // paquetes de Texturas HD marcados
    std::string apkPath;                  // ultimo APK compilado de este juego
    StageState stages[StageCount] = {};
    Notice notice;
};

enum class SummaryAction { None, ApplyPatches, RestoreRom, ShowLog, OpenApkFolder };

// Las cinco etapas y la barra de avance. Devuelve true si se pulsa Cancelar
bool drawPipeline(const StudioState& state, const TaskRunner& task);

// Aviso de la ultima accion, metricas del juego, logo y mods disponibles
SummaryAction drawSummary(StudioState& state, bool busy);

// El aviso de la ultima accion; true si se pide ver el registro
bool drawNotice(const Notice& notice);

// Aviso destacado cuando falta alguna herramienta; true si se pide volver a comprobar
bool drawToolWarning(const std::vector<ToolStatus>& tools, bool checking);

// Lista compacta de herramientas para el panel lateral
void drawToolList(const std::vector<ToolStatus>& tools, bool checking);
