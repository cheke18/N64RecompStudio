#include "rcp_hle.h"
#include <GLES3/gl3.h>
#include <android/log.h>
#include <cstring>
#include <cmath>
#include <vector>
#include <mutex>
#include <atomic>
#include <algorithm>
#include <unordered_map>
#ifdef N64_WINDOWS
#include <windows.h>
#include <wincodec.h>
#include <filesystem>
#endif
#include <string>
#include <set>
#include <chrono>
#include <condition_variable>

#define RCP_LOGI(...) __android_log_print(ANDROID_LOG_INFO, "N64RecompPort", __VA_ARGS__)

// x,y,z,w en espacio de recorte (MVP ya aplicada); u,v en texeles.
struct GlVertex { float x, y, z, w, r, g, b, a, u, v, u1, v1; };  // (u1,v1): segunda textura (TEXEL1)
// Estado RDP/RSP de un lote. cull: bit0 = CULL_FRONT, bit1 = CULL_BACK. tex: indice+1 en g_textures (0 = sin textura)
// cycle: 0 = un ciclo de combinador, 1 = dos ciclos, 2 = copia directa de texels
// decal: ZMODE_DEC, superficie pegada a otra ya dibujada (sombras, calcomanias)
// Recorte G_SETSCISSOR en fracciones de la pantalla N64 (0..65535, origen arriba a la izquierda)
struct Scissor {
    uint16_t x0, y0, x1, y1;
    bool operator==(const Scissor&) const = default;
};
struct DrawState {
    uint32_t cc0, cc1, prim, env;
    int32_t tex;
    uint8_t depthTest, depthCmp, depthWrite, blend, alphaTest, cull, cycle, decal;
    Scissor scissor;
    int32_t tex1;           // indice+1 de la textura TEXEL1 (0 = la misma que TEXEL0)
    uint32_t fogColor;
    uint8_t fog;            // 0 = sin niebla, 1 = factor en el alfa del vertice, 2 = alfa del color de niebla,
                            // 3 = sin niebla: el alfa del color de niebla es el factor de la mezcla con la memoria
                            // 4 = lo mismo con el alfa del vertice (solo al sumar, blend 3)
    uint8_t primLod;        // PRIM_LOD_FRAC de G_SETPRIMCOLOR
    uint8_t zMask;          // triangulos translucidos cuyo destino es la imagen Z: solo marcan la plantilla (stencil)
    uint32_t keyScale, keyCenter;  // G_SETKEYR/GB como 0xRRGGBB00 (0 si el combinador no los lee)
    uint32_t convert;       // K4 y K5 de G_SETCONVERT, solo si el combinador los lee
    uint8_t screenTex;      // bit 0 = TEXEL0, bit 1 = TEXEL1 salen de lo que ya hay dibujado (ver ScreenLoad)
                            // 4 = lote vacio que guarda la superficie, 8 = TEXEL0 sale de lo guardado (ver ScreenCopy)
                            // 16 = lo mismo con TEXEL1; 32 y 64 = TEXEL0 y TEXEL1 salen del cuadro anterior
                            // 128 = la superficie guardada es la segunda
    uint8_t noNear;         // microcodigo .NoN: lo que queda por delante del plano cercano tambien se pinta
    uint8_t zClear;         // borrado de la Z a mitad del cuadro: solo escribe la profundidad (ver pushDepthClear)
    uint8_t zStrict;        // capa plana opaca: a la misma profundidad se queda lo dibujado primero (ver pushTri)
    bool operator==(const DrawState&) const = default;
};
// Transformacion de G_VIEWPORT respecto a la pantalla completa, en espacio de recorte: x' = x*sx + w*tx
struct Viewport { float sx, sy, tx, ty; };
struct DrawBatch { GLint first; GLsizei count; DrawState st; };
struct RspLight { float r, g, b, x, y, z; };
struct FrameBuild { std::vector<GlVertex> verts; std::vector<DrawBatch> batches; };
struct FrameStats { uint32_t vtx, litVtx, mtx, zbTris, cullTris, texTris, rects, zClears; };
// Descriptor de tile RDP (G_SETTILE / G_SETTILESIZE). uls..lrt en 10.2; line y tmem en palabras de 64 bits
struct TileDesc { uint8_t fmt, siz, palette, cms, cmt, masks, maskt, shifts, shiftt; uint16_t line, tmem, uls, ult, lrs, lrt; };
// Entrada de la cache. `version` cambia cada vez que la ranura recibe otro contenido (0 = libre)
struct TexImage { int w, h; uint8_t wrapS, wrapT, linear; std::vector<uint32_t> rgba; uint64_t key; uint32_t version, lastFrame; };  // wrap: 0 repeat, 1 mirror, 2 clamp

// G_SETCOMBINE equivalente a "color y alfa = SHADE"
static const uint32_t CC_SHADE0 = (15u<<20) | (31u<<15) | (7u<<12) | (7u<<9);
static const uint32_t CC_SHADE1 = (15u<<28) | (4u<<15) | (7u<<12) | (4u<<9);
// Memoria de texturas: al superar el limite se descartan las usadas hace mas tiempo hasta bajar a 3/4
static const size_t TEXTURE_BUDGET = 64u << 20;
static const size_t MAX_TEXTURES = 4096;

// Bits de geometry mode comunes a Fast3D y F3DEX2 (los de culling cambian segun ucode)
static const uint32_t GEO_ZBUFFER = 0x00000001u, GEO_LIGHTING = 0x00020000u;
static const uint32_t GEO_TEXTURE_GEN = 0x00040000u, GEO_TEXTURE_GEN_LINEAR = 0x00080000u;
static const uint32_t GEO_FOG = 0x00010000u;
static const uint32_t OTHERH_TEXTPERSP = 0x00080000u;  // G_TP_PERSP
static const uint32_t OTHERH_DEFAULT = OTHERH_TEXTPERSP | 0x00002000u;  // un ciclo, perspectiva, filtrado bilineal
static const uint32_t ZMODE_DECAL = 3u;              // otherModeL bits 10-11
static const Scissor SCISSOR_FULL = { 0, 0, 65535, 65535 };
static const Viewport VIEWPORT_FULL = { 1.f, 1.f, 0.f, 0.f };
// Familias de microcodigo grafico: cambian los codigos y el formato de vertices y triangulos
enum Ucode { UCODE_FAST3D, UCODE_F3DEX, UCODE_F3DEX2 };

static std::vector<uint8_t> g_dmem(4096, 0);
static std::vector<uint32_t> g_segments(16, 0);
static std::vector<GlVertex> g_vtxBuf(64);
static float g_projMtx[16], g_mvStack[16][16], g_mvp[16];
static int g_mvTop = 0;
static float g_fillR = 0.f, g_fillG = 0.f, g_fillB = 0.f;
static uint32_t g_fillWord = 0;    // el color de relleno entero: con imagen de 32 bits es RGBA8888
static bool g_color32 = false;
static uint32_t g_primColor = 0xFFFFFFFFu, g_envColor = 0xFFFFFFFFu;
static uint32_t g_keyScale = 0, g_keyCenter = 0;   // G_SETKEYR/GB, 0xRRGGBB00
static uint32_t g_cc0 = CC_SHADE0, g_cc1 = CC_SHADE1, g_otherL = 0, g_otherH = OTHERH_DEFAULT;
static float g_screenW = 320.f, g_screenH = 240.f;  // resolucion segun la imagen de color (rectangulos 2D)
static uint32_t g_fullRight = 0, g_fullBottom = 0;  // ultimo G_SETSCISSOR que empieza en (0, 0)
// Texturas: TMEM de 4 KB, paleta (mitad alta de TMEM), 8 tiles
// Los primeros 4096 bytes son la TMEM. El resto solo lo usa un G_LOADTILE mayor que ella (Shadow Man carga de una vez su
// rotulo de 160x58 en 32 bits y lo pinta con un solo rectangulo): se guarda entero para muestrear todas sus filas
static uint8_t g_tmem[65536];
static uint32_t g_tmemBigAt = ~0u;       // direccion (palabras) de la ultima carga mayor que la TMEM
static uint32_t g_tmemReadMask = 4095u;  // lo que se lee al decodificar la textura en curso
static uint8_t g_tmemRaw[512];  // palabra cargada con LoadBlock dxt=0: sus filas impares siguen intercambiadas
static uint16_t g_tmemDxt[512];  // palabra cargada con LoadBlock: su dxt (0 = no) y si le toco linea impar al cargar
static uint8_t g_tmemOdd[512];
// En YUV la consola deja U y V en la mitad baja de TMEM y la Y en la alta: la carga ocupa la mitad de palabras bajas que
// aqui, donde va seguida. Se guarda aparte para que lo que se carga detras en la mitad libre no la pise (Vigilante 8 2nd
// Offense pone ahi la mascara de alfa de sus personajes, que salian a rayas). Por palabra: 0 = no es YUV, 1 = YUV, 2 = YUV
// cargado con dxt=0
static uint8_t g_yuv[sizeof(g_tmem)];
static uint8_t g_yuvAt[512];
static const uint8_t* g_tmemRead = g_tmem;  // de donde decodifica la textura en curso
static uint16_t g_tlut[256];
static TileDesc g_tiles[8];
static uint32_t g_timgAddr = 0, g_timgWidth = 1;
static uint32_t g_loadFrom = 0;  // direccion en la RDRAM del primer texel de la ultima carga
static uint8_t g_timgSiz = 0;
static int g_texTile = 0, g_curTex = 0;
static bool g_texDirty = true;
static float g_texW = 1.f, g_texH = 1.f;
static int g_texFromS = 0, g_texFromT = 0;              // primer texel de la textura resuelta (solo rectangulos)
static std::vector<TexImage> g_textures;                  // protegido por g_triMutex
static std::unordered_map<uint64_t, int> g_texCache;      // solo el parser
static std::vector<int> g_texFree;                       // ranuras libres (solo el parser)
static size_t g_texBytes = 0;                            // solo el parser
static uint32_t g_texVersion = 0, g_parseFrame = 0;      // solo el parser
static uint32_t g_evictions = 0;                         // protegido por g_triMutex
static std::atomic<bool> g_trimRequested{ false };
static std::atomic<bool> g_glLost{ false };
static uint32_t g_fogColor = 0, g_blendColor = 0;
static uint32_t g_primDepth = 0;  // G_SETPRIMDEPTH
static float g_fogMul = 0.f, g_fogOffset = 0.f;
static uint8_t g_primLod = 0;
// G_SETCONVERT: K4 (entrada B = 7 del combinador) y K5 (entrada C = 15), de 9 bits con signo. Conker ilumina con K5 las
// partes sin textura de sus personajes, (SHADE - ENV) * K5 + PRIM: sin el, el hocico salia negro
static uint32_t g_convert = 0;
static float convertK4(uint32_t w) { const int k = (int)((w >> 9) & 0x1FFu); return (k >= 0x180 ? k - 0x200 : k) / 255.f; }
static float convertK5(uint32_t w) { const int k = (int)(w & 0x1FFu); return (k >= 0x100 ? k - 0x200 : k) / 255.f; }
static int g_curTex1 = 0;
static uint32_t g_texLevel = 0;  // ultimo nivel de mipmap (G_TEXTURE o la orden de triangulo del RDP)
static float g_tex1W = 1.f, g_tex1H = 1.f;
static uint32_t g_geomMode = 0;
static bool g_f3dex2 = false, g_texOn = false;
static Scissor g_scissor = SCISSOR_FULL;
static struct PixelScissor { int x0 = 0, y0 = 0, x1 = 1024, y1 = 1024; } g_scissorPx;  // para lo que se escribe en la RDRAM
static Viewport g_viewport = VIEWPORT_FULL;
static float g_clipRatio = 1.f;                         // G_MW_CLIP: hasta donde recorta el RSP, en ventanas graficas
static uint32_t g_rdpHalf1 = 0;                          // destino de G_BRANCH_Z
static float g_texScaleS = 1.f, g_texScaleT = 1.f;
static RspLight g_lights[8];
static int g_numDirLights = 1;
static RspLight g_lookat[2] = { { 0, 0, 0, 127, 0, 0 }, { 0, 0, 0, 0, 127, 0 } };  // ejes X e Y de G_TEXTURE_GEN
static bool g_isRect = false;                            // rastreador para rectangulos 2D con textura (textos/dialogos)

static uint32_t cycleType() { return (g_otherH >> 20) & 3u; }          // 0 = 1, 1 = 2, 2 = copia, 3 = relleno
static bool linearFilter() { return ((g_otherH >> 12) & 3u) != 0u; }   // G_TF_POINT = 0
static uint32_t tlutType() { return (g_otherH >> 14) & 3u; }           // 3 = paleta IA16; otro = RGBA16
static uint32_t g_colorImg = 0, g_depthImg = 0;
static uint32_t g_colorWidth = 0, g_lastDepthImg = 0;  // la ultima imagen de profundidad vale entre tareas
static bool g_color16 = false;
static bool g_s2dex = false;                           // microcodigo 2D: otros codigos para 0x01..0x0B
static bool g_lineUcode = false;
// F3DAM (Hey You, Pikachu!): F3DEX2 cuya escala de textura es s1.15 (0x8000 = 1) y cuya escala T llega aparte, con
// G_MOVEWORD(G_MW_FOG, 0x10)
static bool g_fam = false;
// Microcodigos "NoN" (No Near clipping): el RSP no recorta contra el plano cercano y el RDP satura la profundidad
static bool g_noNear = false;
static FrameStats g_stats{};
static std::mutex g_parseMutex;  // el parser se invoca desde el hilo CPU y desde el bucle principal
static std::mutex g_triMutex;
static std::condition_variable g_frameCv;  // avisa de un cuadro nuevo (con g_triMutex)
static std::vector<GlVertex> g_submittedTris;
static std::vector<DrawBatch> g_submittedBatches;
static uint32_t g_submitSeq = 0;
static std::atomic<uint32_t> g_drawCalls{ 0 };
// Cuadro sobre un fondo que esta en la RDRAM (Resident Evil 2): el juego copia su escenario prerenderizado al
// framebuffer con un G_BG_COPY de otro ancho (una copia lineal, que se hace en memoria) y dibuja encima en las
// tareas siguientes. Esas tareas se juntan y el cuadro se presenta cuando el VI pasa a mostrar ese framebuffer.
// Hay uno por framebuffer: el juego prepara el fondo del cuadro siguiente mientras aun dibuja el actual.
// En esos juegos, una tarea que solo borra la pantalla tambien empieza un cuadro (sin fondo): la pantalla de estado de
// Resident Evil 2 son varias tareas y acaba borrando un bufer que no se muestra; presentando cada una salia lisa
struct MemoryFrame { uint32_t image = 0, pixels = 0, order = 0, tasks = 0; bool pending = false; std::vector<GlVertex> verts; std::vector<DrawBatch> batches; };
static MemoryFrame g_memFrames[3];  // protegidos por g_parseMutex
static std::atomic<uint32_t> g_shownOrigins[8];  // ultimas imagenes que ha mostrado el VI
// Hay alguno sin presentar. El VI se escribe en cada retrazo: sin esto esperaria a la tarea que se esta dibujando
static std::atomic<bool> g_memPending{ false };
static bool g_memBackgrounds = false;  // el juego ha usado alguna vez un fondo en la RDRAM
// Cuadro repartido en varias tareas (Virtual Pool 64: marcador y mesa por separado, y a veces solo una de las dos): desde
// que se ve, las tareas se juntan hasta que el VI muestra su imagen y la superficie conserva lo anterior, como la memoria
static bool g_splitFrames = false;             // protegido por g_parseMutex
static bool g_submittedRetain = false;         // protegido por g_triMutex
static std::atomic<uint32_t> g_viSwaps{ 0 };   // cambios del origen que lee el VI
static std::atomic<uint32_t> g_viOrigin{ 0 };  // origen que lee ahora
// Michael Owen's WLS 2000 (ZSortp) dibuja cada pantalla de sus menus una sola vez y despues solo lo que cambia
static std::atomic<bool> g_keepSurface{ false };
static uint32_t g_takenSeq = 0;                // ultima entrega recogida para pintar (protegido por g_triMutex)

// Empieza el cuadro pendiente de `image`: en su hueco, en uno libre o en el mas antiguo. `pixels` = 0: sin fondo
static MemoryFrame* claimMemoryFrame(uint32_t image, uint32_t pixels) {
    MemoryFrame* slot = nullptr;
    for (MemoryFrame& m : g_memFrames) if (m.image == image) slot = &m;
    if (!slot)
        for (MemoryFrame& m : g_memFrames)
            if (!slot || (slot->pending && (!m.pending || m.order < slot->order))) slot = &m;
    static uint32_t s_order = 0;
    slot->image = image; slot->pixels = pixels; slot->order = ++s_order; slot->tasks = 0; slot->pending = true;
    slot->verts.clear(); slot->batches.clear();
    g_memPending = true;
    return slot;
}
static uint32_t g_drawImage = 0;   // imagen de color de la ultima primitiva de la tarea
static uint32_t g_paintImage = 0;  // idem, sin contar los rellenos lisos (borrados)
// El RDP conserva la imagen de color entre tareas: una lista que no la fija sigue dibujando en la anterior
static uint32_t g_lastColorImg = 0;
static int g_memTexture = 0;       // ranura (indice + 1) del fondo en g_textures, fuera de la cache
static GLuint g_rcpProg = 0, g_rcpVao = 0, g_rcpVbo = 0;
// Contadores de rendimiento; rcp_hle_take_perf los lee y los pone a cero
static std::atomic<uint32_t> g_perfTasks{ 0 }, g_perfRenders{ 0 }, g_perfGlDraws{ 0 };
static std::atomic<uint64_t> g_perfSubmitNs{ 0 }, g_perfRenderNs{ 0 }, g_perfUploadNs{ 0 };
static uint64_t perfNowNs() {
    return (uint64_t)std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}
// Suma a `total` el tiempo que vive el objeto
struct PerfScope {
    std::atomic<uint64_t>& total; uint64_t t0;
    explicit PerfScope(std::atomic<uint64_t>& t) : total(t), t0(perfNowNs()) {}
    ~PerfScope() { total += perfNowNs() - t0; }
};

extern "C" void rcp_hle_take_perf(RcpPerf* out) {
    out->tasks = g_perfTasks.exchange(0); out->renders = g_perfRenders.exchange(0); out->glDraws = g_perfGlDraws.exchange(0);
    out->submitNs = g_perfSubmitNs.exchange(0); out->renderNs = g_perfRenderNs.exchange(0); out->uploadNs = g_perfUploadNs.exchange(0);
}

static void setIdentity(float m[16]) {
    std::memset(m, 0, 64);
    m[0] = m[5] = m[10] = m[15] = 1.f;
}

static void mulMat4(float out[16], const float a[16], const float b[16]) {
    float r[16];
    for (int c = 0; !(c >= 4); ++c)
        for (int l = 0; !(l >= 4); ++l)
            r[c*4+l] = a[l]*b[c*4] + a[4+l]*b[c*4+1] + a[8+l]*b[c*4+2] + a[12+l]*b[c*4+3];
    std::memcpy(out, r, 64);
}

static void updateMvp() { mulMat4(g_mvp, g_projMtx, g_mvStack[g_mvTop]); }

extern "C" void rcp_hle_init(void) {
    // DMEM no se borra aqui: empieza a cero y la carga de la ROM, que va antes, deja lo que escribiria el IPL3
    std::fill(g_segments.begin(), g_segments.end(), 0);
    setIdentity(g_projMtx); setIdentity(g_mvStack[0]); g_mvTop = 0; updateMvp();
}

extern "C" void rcp_hle_write_dmem(uint32_t offset, uint32_t val) {
    uint32_t o = offset & 0xFFCu;
    g_dmem[o] = (uint8_t)(val >> 24); g_dmem[o+1] = (uint8_t)(val >> 16);
    g_dmem[o+2] = (uint8_t)(val >> 8); g_dmem[o+3] = (uint8_t)val;
}

extern "C" uint32_t rcp_hle_read_dmem(uint32_t offset) {
    uint32_t o = offset & 0xFFCu;
    return ((uint32_t)g_dmem[o] << 24) | ((uint32_t)g_dmem[o+1] << 16) | ((uint32_t)g_dmem[o+2] << 8) | g_dmem[o+3];
}

extern "C" uint32_t rcp_hle_get_draw_calls(void) { return g_drawCalls.load(); }
extern "C" uint32_t rcp_hle_color_image(void) { return g_colorImg; }  // la llama el hilo que acaba de analizar la tarea
static std::atomic<bool> g_stretch{ false };
static std::atomic<uint32_t> g_screenWidth{ 320u };
extern "C" void rcp_hle_set_vi_width(uint32_t width) { g_screenWidth.store(width); }
// Columnas y lineas del framebuffer que saca el VI segun H_VIDEO/V_VIDEO y X_SCALE/Y_SCALE, y esas escalas
static std::atomic<uint32_t> g_viColumns{ 0u }, g_viRows{ 0u }, g_viColumnScale{ 0x200u }, g_viRowScale{ 0x400u };
extern "C" void rcp_hle_set_vi_columns(uint32_t columns, uint32_t xScale) { g_viColumns.store(columns); g_viColumnScale.store(xScale); }
extern "C" void rcp_hle_set_vi_rows(uint32_t rows, uint32_t yScale) { g_viRows.store(rows); g_viRowScale.store(yScale); }
// Lode Runner 3-D: lineas de 640 en memoria de las que el VI solo saca 320 (la imagen es de 320x480). Con la mitad o
// poco mas a la vista, la pantalla es ese trozo; los recortes pequenos (bordes de sobrebarrido) no cuentan.
// MRC en carrera: el VI ademas amplia (X_SCALE 0x1B3, Y_SCALE 0x366: 271x201 de 320x240 a toda la pantalla). Ahi tambien
// es ese trozo si la escala amplia mas del 5 % sobre la normal (stride * 1024 / 640 a lo ancho, 0x400 a lo alto)
static uint32_t visibleColumns(uint32_t stride) {
    const uint32_t columns = g_viColumns.load();
    const bool zoomed = g_viColumnScale.load() * 640u * 20u < stride * 1024u * 19u;
    return columns >= 160u && columns < stride && (zoomed || columns * 5u <= stride * 3u) ? columns : stride;
}
static uint32_t visibleRows(uint32_t height) {
    const uint32_t rows = g_viRows.load();
    const bool zoomed = g_viRowScale.load() * 20u < 1024u * 19u;
    return zoomed && rows >= 120u && rows * 20u < height * 19u ? rows : height;  // PAL estirado a 288 lineas: 240, entero
}
static std::atomic<bool> g_viHalfHeight{ false };
extern "C" void rcp_hle_set_vi_half_height(int half) { g_viHalfHeight.store(half != 0); }
// Alto de una imagen de 640 de ancho: 240 si el VI solo saca ~237 lineas y 480 si no, salvo que el juego tenga un alto
// propio que el VI reduce a la pantalla (Rat Attack: 640x320 con Y_SCALE 0x555; como 480, el tercio de abajo salia negro).
// Se cree al recorte del juego cuando coincide con las lineas que saca el VI
static uint32_t wideHeight(uint32_t bottom) {
    if (g_viHalfHeight.load()) return 240u;
    const uint32_t rows = g_viRows.load();
    return rows > 300u && rows < 440u && bottom + 8u >= rows && bottom <= rows + 8u ? bottom : 480u;
}
static std::atomic<int> g_renderScale{ 3 }, g_msaaSamples{ 2 }, g_shaderCache{ 1 };
static std::string g_shaderCacheDir;
static std::mutex g_shaderCacheMutex;

extern "C" void rcp_hle_set_stretch(int stretch) { g_stretch.store(stretch != 0); }
extern "C" void rcp_hle_set_quality(int scale, int msaa, int shaderCache, const char* cacheDir) {
    g_renderScale.store(std::clamp(scale, 1, 12));
    g_msaaSamples.store((msaa == 2 || msaa == 4) ? msaa : 0);
    g_shaderCache.store(shaderCache != 0 ? 1 : 0);
    if (cacheDir && *cacheDir) {
        std::lock_guard<std::mutex> lk(g_shaderCacheMutex);
        g_shaderCacheDir = cacheDir;
    }
}
extern "C" void rcp_hle_gl_lost(void) { g_glLost.store(true); }
extern "C" void rcp_hle_trim_textures(void) { g_trimRequested.store(true); }

extern "C" uint32_t rcp_hle_wait_frame(uint32_t lastSeq, uint32_t timeoutMs) {
    std::unique_lock<std::mutex> lk(g_triMutex);
    g_frameCv.wait_for(lk, std::chrono::milliseconds(timeoutMs), [lastSeq] { return g_submitSeq != lastSeq; });
    return g_submitSeq;
}

static uint32_t resolveAddr(uint32_t addr) {
    if (addr == 0) return 0;
    // El RSP toma el segmento de los bits 24-27 aunque el bit 31 este puesto: Shadows of the Empire usa 0x84xxxxxx con
    // bases "negativas" en el segmento 4. Solo 0x80xxxxxx / 0xA0xxxxxx (segmento 0) son direcciones directas
    if (addr >= 0x80000000u && addr < 0xC0000000u && !(addr & 0x0F000000u)) return addr & 0x007FFFFFu;
    return (g_segments[(addr >> 24) & 0x0Fu] + (addr & 0x00FFFFFFu)) & 0x007FFFFFu;
}

static inline uint8_t rdByte(const uint8_t* r, uint32_t p) { return r[(p & 0x007FFFFFu) ^ 3u]; }
static inline uint32_t rdBE32(const uint8_t* r, uint32_t p) {
    return ((uint32_t)rdByte(r,p) << 24) | ((uint32_t)rdByte(r,p+1) << 16) | ((uint32_t)rdByte(r,p+2) << 8) | rdByte(r,p+3);
}
static inline int16_t rdBE16S(const uint8_t* r, uint32_t p) { return (int16_t)(((uint16_t)rdByte(r,p) << 8) | rdByte(r,p+1)); }
static inline uint16_t rdBE16U(const uint8_t* r, uint32_t p) { return ((uint16_t)rdByte(r,p) << 8) | rdByte(r,p+1); }
static void loadN64Matrix(const uint8_t* r, uint32_t a, float outM[16]) {
    // N64 usa vector fila (v*M) fila a fila: el mismo orden plano es la matriz column-major para M*v
    // (traslacion en los indices 12..14). No transponer.
    for (int i = 0; !(i >= 16); ++i)
        outM[i] = (float)rdBE16S(r, a+i*2) + ((float)rdBE16U(r, a+32+i*2) / 65536.f);
}

static void applyMatrixCmd(const uint8_t* r, uint32_t a, uint8_t fl, bool f2) {
    if (a == 0 || a + 64 > 0x00800000u) return;
    float m[16]; loadN64Matrix(r, a, m);
    g_stats.mtx++;
    bool proj = f2 ? ((fl & 4) != 0) : ((fl & 1) != 0);
    bool load = ((fl & 2) != 0);
    bool push = f2 ? ((fl & 1) == 0) : ((fl & 4) != 0);
    if (proj) { if (load) std::memcpy(g_projMtx, m, 64); else mulMat4(g_projMtx, g_projMtx, m); }
    else {
        if (push && !(g_mvTop >= 15)) { std::memcpy(g_mvStack[g_mvTop+1], g_mvStack[g_mvTop], 64); g_mvTop++; }
        if (load) std::memcpy(g_mvStack[g_mvTop], m, 64); else mulMat4(g_mvStack[g_mvTop], g_mvStack[g_mvTop], m);
    }
    updateMvp();
}

// Normal en el espacio de las luces (transformada por la modelview), unitaria
static void transformNormal(float nx, float ny, float nz, float& tx, float& ty, float& tz) {
    const float* m = g_mvStack[g_mvTop];
    tx = m[0]*nx + m[4]*ny + m[8]*nz; ty = m[1]*nx + m[5]*ny + m[9]*nz; tz = m[2]*nx + m[6]*ny + m[10]*nz;
    const float len = std::sqrt(tx*tx + ty*ty + tz*tz);
    if (len > 0.0001f) { tx /= len; ty /= len; tz /= len; }
}

static float lightDot(const RspLight& l, float tx, float ty, float tz) {
    const float len = std::sqrt(l.x*l.x + l.y*l.y + l.z*l.z);
    return len > 0.0001f ? (tx*l.x + ty*l.y + tz*l.z) / len : 0.f;
}

// Iluminacion RSP basica: ambiente + luces direccionales
static void shadeVertex(float tx, float ty, float tz, float& r, float& g, float& b) {
    const RspLight& amb = g_lights[std::min(g_numDirLights, 7)];
    r = amb.r; g = amb.g; b = amb.b;
    for (int i = 0; !(i >= g_numDirLights) && !(i >= 7); ++i) {
        const RspLight& l = g_lights[i];
        const float d = std::max(0.f, lightDot(l, tx, ty, tz));
        r += l.r * d; g += l.g * d; b += l.b * d;
    }
    r = std::min(r, 1.f); g = std::min(g, 1.f); b = std::min(b, 1.f);
}

// Perfect Dark: vertices de 12 bytes (x, y, z, indice de color, s, t) y los 4 bytes de color o normal en una tabla aparte
// que fija la orden 0x07
static bool g_pdVtx = false;
static uint32_t g_pdColorBase = 0;
// Conker's Bad Fur Day (F3DEXBG, sobre F3DEX2): las normales X,Y van en una tabla aparte (orden G_MOVEMEM 14), la Z en el
// campo `flag` del vertice y el color del vertice sigue siendo un color, que la luz multiplica
static bool g_cbfd = false, g_cbfdBg = false;
static uint32_t g_cbfdNormals = 0;
// Sus luces, como quedan en la DMEM desde 0x260: ranuras de 48 bytes (color; direccion en 8..10; fuerza en 12; posicion
// s16 x, y, z, w en 32). La 0 y la 1 son los ejes de reflejo, de la 2 a la n las puntuales, la n+1 la direccional y la n+2
// la ambiente. g_cbfdCoord es lo que escribe G_MOVEWORD 0x10: escala (enteros y fracciones) y desplazamiento de x, y, z, w
static uint8_t g_cbfdLightRam[14 * 48] = {}, g_cbfdCoord[48] = {};
static uint32_t g_cbfdLights = 0;  // n

// Coseno de su F3DEX.NoN: la direccion pasa a coordenadas del modelo en coma fija y se normaliza truncando los cuadrados,
// y la normal entra cruda (-128..127). Con matrices muy pequenas (los logotipos) la direccion sale corta, como en consola
static float cbfdDot(float dx, float dy, float dz, const float* normal) {
    const float* m = g_mvStack[g_mvTop];
    const float t[3] = { std::floor((m[0]*dx + m[1]*dy + m[2]*dz) * 256.f), std::floor((m[4]*dx + m[5]*dy + m[6]*dz) * 256.f),
                         std::floor((m[8]*dx + m[9]*dy + m[10]*dz) * 256.f) };
    float len2 = 0.f;
    for (int k = 0; k < 3; ++k) len2 += std::floor(t[k] * t[k] / 65536.f);
    const float len = 2.f * std::sqrt(std::max(1.f, len2));
    float sum = 0.f;
    for (int k = 0; k < 3; ++k) sum += normal[k] * std::max(-128.f, std::min(127.f, std::floor(t[k] / len)));
    return sum / 16384.f;
}

// El vertice se ilumina segun su posicion de recorte pasada por g_cbfdCoord: cada puntual da su color entero hasta
// 2048 * fuerza / distancia^2 y con normal (el F3DEX.NoN, no el F3DEXBG de los escenarios) se suman la direccional y, si la
// geometria pide G_POINT_LIGHTING, el coseno de cada puntual. Un vertice con el bit 15 de `flag` no pasa por aqui
static void cbfdLight(const float clip[4], const float* normal, float& r, float& g, float& b) {
    auto s16 = [](const uint8_t* p) { return (int16_t)((p[0] << 8) | p[1]); };
    auto facing = [&](const uint8_t* l) { return std::max(0.f, cbfdDot((float)(int8_t)l[8], (float)(int8_t)l[9], (float)(int8_t)l[10], normal)); };
    float at[4];
    for (int k = 0; k < 4; ++k) {
        const float scale = s16(g_cbfdCoord + 2*k) + (uint16_t)s16(g_cbfdCoord + 16 + 2*k) / 65536.f;
        at[k] = std::floor((clip[k] + s16(g_cbfdCoord + 32 + 2*k)) * scale);
    }
    const uint8_t* ambient = g_cbfdLightRam + (g_cbfdLights + 2u) * 48u;
    float sum[3] = { (float)ambient[0], (float)ambient[1], (float)ambient[2] };
    if (normal) {
        const uint8_t* l = g_cbfdLightRam + (g_cbfdLights + 1u) * 48u;
        const float d = facing(l);
        for (int c = 0; c < 3; ++c) sum[c] += l[c] * d;
    }
    for (uint32_t i = 2; i <= g_cbfdLights; ++i) {
        const uint8_t* l = g_cbfdLightRam + i * 48u;
        float d2 = 0.f;
        for (int k = 0; k < 4; ++k) { const float d = at[k] - s16(l + 32 + 2*k); d2 += d * d; }
        float f = d2 > 0.f ? std::min(1.f, 2048.f * l[12] / d2) : (l[12] ? 1.f : 0.f);
        if (normal && (g_geomMode & 0x00400000u)) f *= facing(l);
        for (int c = 0; c < 3; ++c) sum[c] += l[c] * f;
    }
    r *= std::min(sum[0], 255.f) / 256.f; g *= std::min(sum[1], 255.f) / 256.f; b *= std::min(sum[2], 255.f) / 256.f;
}

// G_MOVEMEM de luces: a la copia de la DMEM, en el desplazamiento y con la longitud de la orden
static void cbfdLightMem(const uint8_t* r, uint32_t w0, uint32_t a) {
    const uint32_t offset = ((w0 >> 8) & 0xFFu) * 8u, length = (((w0 >> 19) & 0x1Fu) + 1u) * 8u;
    if (offset + length > sizeof(g_cbfdLightRam) || a == 0 || a + length > 0x00800000u) return;
    for (uint32_t i = 0; i < length; ++i) g_cbfdLightRam[offset + i] = rdByte(r, a + i);
}
// F3DFLX (los vehiculos de F-Zero X): G_TEXTURE_GEN no genera coordenadas de textura, da el alfa del vertice. Sale de una
// tabla de 256 bytes que el juego carga en la DMEM con G_DMA_IO (el brillo del reflejo), indexada por el producto de la
// normal y el eje Y de reflejo. Con el alfa del vertice (255) la mezcla con la niebla los dejaba del color de la pista
static bool g_flx = false;
static uint8_t g_flxAlpha[256] = {};

// G_DMA_IO: solo interesa la lectura de esa tabla, que el microcodigo consulta en la DMEM 0x8B0
static void flxDma(const uint8_t* r, uint32_t w0, uint32_t a) {
    if ((w0 & 0x00800000u) || ((w0 >> 13) & 0x3FFu) * 8u != 0x8B0u || (w0 & 0xFFFu) + 1u < 256u || a == 0 || a + 256u > 0x00800000u) return;
    for (uint32_t i = 0; i < 256u; ++i) g_flxAlpha[i] = rdByte(r, a + i);
}

// Como el microcodigo: el eje pasa a coordenadas del modelo, unitario, y la normal entra sin normalizar (-128..127)
static float flxVertexAlpha(float nx, float ny, float nz) {
    const float* m = g_mvStack[g_mvTop];
    const RspLight& l = g_lookat[1];
    const float x = m[0]*l.x + m[1]*l.y + m[2]*l.z, y = m[4]*l.x + m[5]*l.y + m[6]*l.z, z = m[8]*l.x + m[9]*l.y + m[10]*l.z;
    const float len = std::sqrt(x*x + y*y + z*z);
    const float d = len > 0.0001f ? (nx*x + ny*y + nz*z) / len : 0.f;
    return g_flxAlpha[128 + (int)std::floor(std::max(-128.f, std::min(127.f, d)))] / 255.f;
}

static void loadVertices(const uint8_t* r, uint32_t va, uint32_t v0, uint32_t n) {
    const uint32_t stride = g_pdVtx ? 12u : 16u;
    if (n > 64 || v0 > 64 || v0 + n > 64 || va == 0 || va + n * stride > 0x00800000u) return;
    for (uint32_t i = 0; !(i >= n); ++i) {
        uint32_t vp = va + i * stride;
        const uint32_t col = g_pdVtx ? ((g_pdColorBase + rdByte(r, vp+7)) & 0x007FFFFFu) : vp + 12u;  // donde esta el color
        float vx = (float)rdBE16S(r, vp), vy = (float)rdBE16S(r, vp+2), vz = (float)rdBE16S(r, vp+4);
        float cx = g_mvp[0]*vx + g_mvp[4]*vy + g_mvp[8]*vz + g_mvp[12];
        float cy = g_mvp[1]*vx + g_mvp[5]*vy + g_mvp[9]*vz + g_mvp[13];
        float cz = g_mvp[2]*vx + g_mvp[6]*vy + g_mvp[10]*vz + g_mvp[14];
        float cw = g_mvp[3]*vx + g_mvp[7]*vy + g_mvp[11]*vz + g_mvp[15];
        // vp+8 / vp+10: s,t en S10.5, escalados por G_TEXTURE
        float tu = (float)rdBE16S(r, vp+8) * g_texScaleS / 32.f, tv = (float)rdBE16S(r, vp+10) * g_texScaleT / 32.f;
        float cr = rdByte(r,col)/255.f, cg = rdByte(r,col+1)/255.f, cb = rdByte(r,col+2)/255.f;
        float reflected = -1.f;  // alfa que sustituye al del vertice (F3DFLX)
        if (g_geomMode & GEO_LIGHTING) {  // bytes 12..14 son la normal, no el color
            float tx, ty, tz;
            const bool table = g_cbfd && !g_cbfdBg;  // el F3DEXBG toma de normal (para el reflejo) los bytes del color
            const uint32_t normal = table ? ((g_cbfdNormals + (v0 + i) * 2u) & 0x007FFFFFu) : col;
            const float raw[3] = { (float)(int8_t)rdByte(r,normal), (float)(int8_t)rdByte(r,normal+1), (float)(int8_t)rdByte(r, table ? vp+7u : col+2u) };
            transformNormal(raw[0], raw[1], raw[2], tx, ty, tz);
            if (!g_cbfd) shadeVertex(tx, ty, tz, cr, cg, cb);
            else if (!(rdByte(r, vp+6u) & 0x80u)) { const float clip[4] = { cx, cy, cz, cw }; cbfdLight(clip, g_cbfdBg ? nullptr : raw, cr, cg, cb); }
            g_stats.litVtx++;
            if (g_flx && (g_geomMode & GEO_TEXTURE_GEN))
                reflected = flxVertexAlpha((float)(int8_t)rdByte(r,normal), (float)(int8_t)rdByte(r,normal+1), (float)(int8_t)rdByte(r,col+2u));
            else if (g_geomMode & GEO_TEXTURE_GEN) {  // coordenadas de reflejo a partir de la normal (brillos, metal)
                float uv[2];
                for (int k = 0; k < 2; ++k) {
                    const float d = std::max(-1.f, std::min(1.f, g_cbfd ? cbfdDot(g_lookat[k].x, g_lookat[k].y, g_lookat[k].z, raw)
                                                                        : lightDot(g_lookat[k], tx, ty, tz)));
                    uv[k] = (g_geomMode & GEO_TEXTURE_GEN_LINEAR) ? std::acos(-d) / 3.14159265f : (d + 1.f) * 0.5f;
                }
                tu = uv[0] * g_texScaleS * 65536.f / 64.f; tv = uv[1] * g_texScaleT * 65536.f / 64.f;  // en texeles
            }
        }
        g_stats.vtx++;
        float ca = reflected >= 0.f ? reflected : rdByte(r,col+3)/255.f;
        if (g_geomMode & GEO_FOG) {  // el RSP sustituye el alfa por el factor de niebla segun la profundidad
            const float depth = cw > 0.0001f ? std::max(-1.f, std::min(1.f, cz / cw)) : -1.f;
            ca = std::max(0.f, std::min(255.f, depth * g_fogMul + g_fogOffset)) / 255.f;
        }
        cx = cx * g_viewport.sx + cw * g_viewport.tx; cy = cy * g_viewport.sy + cw * g_viewport.ty;
        g_vtxBuf[v0+i] = { cx, cy, cz, cw, cr, cg, cb, ca, tu, tv, tu, tv };  // PRIM/ENV los aplica el combinador
    }
}

// ---- Microcodigo grafico de Rare (Diddy Kong Racing, Jet Force Gemini, Mickey's Speedway USA) ----------------------
// Parte de Fast3D, pero el juego calcula las matrices enteras y las elige por ranura, los vertices son de 10 bytes sin
// coordenadas de textura y cada triangulo trae las suyas
static int g_dkr = 0;                        // 0 = otro microcodigo, 1 = Diddy Kong Racing, 2 = la variante de Jet Force Gemini
static uint32_t g_dkrMtxBase = 0, g_dkrVtxBase = 0, g_dkrNext = 0;
static bool g_dkrBillboard = false;
static float g_dkrAnchor[4] = {};            // vertice 0 antes del encuadre: los carteles se colocan sobre el

// El microcodigo no lleva su nombre en los datos: se reconoce por la suma de control de sus primeros 4 KB
static int dkrMicrocode(const uint8_t* rdram, uint32_t text) {
    text &= 0x007FFFF8u;
    if (text == 0 || text + 4096u > 0x00800000u) return 0;
    static uint32_t s_at[4] = {}, s_head[4][2] = {}; static int s_kind[4] = {}, s_next = 0;
    uint32_t head[2]; std::memcpy(head, rdram + text, 8);
    for (int i = 0; i < 4; ++i) if (s_at[i] == text && s_head[i][0] == head[0] && s_head[i][1] == head[1]) return s_kind[i];
    uint32_t crc = 0xFFFFFFFFu;
    for (uint32_t i = 0; i < 4096u; ++i) { crc ^= rdram[text + i]; for (int k = 0; k < 8; ++k) crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u))); }
    crc = ~crc;
    const int kind = (crc == 0x6E6FC893u || crc == 0x8D91244Fu) ? 1 : (crc == 0xBDE9D1FBu ? 2 : (crc == 0x1C4F7869u ? 3 : 0));  // 3: Perfect Dark
    const int slot = s_next++ & 3;
    s_at[slot] = text; s_head[slot][0] = head[0]; s_head[slot][1] = head[1]; s_kind[slot] = kind;
    if (kind == 1 || kind == 2) { static int s_logs = 0; if (s_logs < 1) { ++s_logs; RCP_LOGI("RCP microcodigo: Rare (%s)", kind == 1 ? "Diddy Kong Racing" : "Jet Force Gemini"); } }
    return kind;
}

// G_DMA_MTX: matriz completa (modelo, vista y proyeccion) a una ranura; con `multiplica`, sobre la de la ranura 0
static void dkrMatrix(const uint8_t* r, uint32_t w0, uint32_t w1) {
    if ((w0 & 0xFFFFu) != 64u) return;
    uint32_t slot = (w0 >> 16) & 0xFu; bool multiply = false;
    if (slot == 0) slot = (w0 >> 22) & 3u; else multiply = (w0 & 0x00800000u) != 0;
    const uint32_t at = (g_dkrMtxBase + resolveAddr(w1)) & 0x007FFFFFu;
    if (at == 0 || at + 64u > 0x00800000u) return;
    float m[16]; loadN64Matrix(r, at, m);
    g_stats.mtx++;
    if (multiply) mulMat4(g_mvStack[slot], g_mvStack[0], m); else std::memcpy(g_mvStack[slot], m, 64);
    setIdentity(g_projMtx); g_mvTop = (int)slot; updateMvp();
}

static void dkrVertices(const uint8_t* r, uint32_t w0, uint32_t w1) {
    const uint32_t n = ((w0 >> 19) & 31u) + (g_dkr == 1 ? 1u : 0u), field = (w0 >> 9) & 31u;
    if (!(w0 & 0x00010000u)) g_dkrNext = 0;  // sin el indicador de anadir se empieza de nuevo
    else if (g_dkrBillboard) g_dkrNext = 1;  // el 0 es el punto de apoyo de los carteles
    const uint32_t first = g_dkrNext + field, va = (g_dkrVtxBase + resolveAddr(w1)) & 0x007FFFFFu;
    g_dkrNext += n;
    if (n == 0 || first + n > 64u || va == 0 || va + n * 10u > 0x00800000u) return;
    for (uint32_t i = 0; i < n; ++i) {
        const uint32_t vp = va + i * 10u;
        const float vx = (float)rdBE16S(r, vp), vy = (float)rdBE16S(r, vp + 2), vz = (float)rdBE16S(r, vp + 4);
        float cx = g_mvp[0]*vx + g_mvp[4]*vy + g_mvp[8]*vz + g_mvp[12];
        float cy = g_mvp[1]*vx + g_mvp[5]*vy + g_mvp[9]*vz + g_mvp[13];
        float cz = g_mvp[2]*vx + g_mvp[6]*vy + g_mvp[10]*vz + g_mvp[14];
        float cw = g_mvp[3]*vx + g_mvp[7]*vy + g_mvp[11]*vz + g_mvp[15];
        if (g_dkrBillboard && first + i != 0) { cx += g_dkrAnchor[0]; cy += g_dkrAnchor[1]; cz += g_dkrAnchor[2]; cw += g_dkrAnchor[3]; }
        if (first + i == 0) { g_dkrAnchor[0] = cx; g_dkrAnchor[1] = cy; g_dkrAnchor[2] = cz; g_dkrAnchor[3] = cw; }
        float alpha = rdByte(r, vp + 9) / 255.f;
        if (g_geomMode & GEO_FOG) {
            const float depth = cw > 0.0001f ? std::max(-1.f, std::min(1.f, cz / cw)) : -1.f;
            alpha = std::max(0.f, std::min(255.f, depth * g_fogMul + g_fogOffset)) / 255.f;
        }
        cx = cx * g_viewport.sx + cw * g_viewport.tx; cy = cy * g_viewport.sy + cw * g_viewport.ty;
        g_vtxBuf[first + i] = { cx, cy, cz, cw, rdByte(r, vp + 6) / 255.f, rdByte(r, vp + 7) / 255.f, rdByte(r, vp + 8) / 255.f, alpha, 0.f, 0.f, 0.f, 0.f };
        g_stats.vtx++;
    }
}

static void pushTri(FrameBuild& f, int i0, int i1, int i2);

// G_DMA_TRI: hasta 16 triangulos de 16 bytes {indicadores, v0, v1, v2, s0, t0, s1, t1, s2, t2}; 0x40 = dos caras
static void dkrTriangles(FrameBuild& f, const uint8_t* r, uint32_t w0, uint32_t w1) {
    const uint32_t n = ((w0 >> 20) & 0xFu) + 1u, at = resolveAddr(w1);
    const bool textured = ((w0 >> 16) & 0xFu) != 0;
    g_dkrNext = 0;
    if (at == 0 || at + n * 16u > 0x00800000u) return;
    if (textured != g_texOn) { g_texOn = textured; g_texDirty = true; }
    for (uint32_t k = 0; k < n; ++k) {
        const uint32_t tri = at + k * 16u;
        const uint32_t index[3] = { rdByte(r, tri + 1), rdByte(r, tri + 2), rdByte(r, tri + 3) };
        if (index[0] >= 64u || index[1] >= 64u || index[2] >= 64u) continue;
        g_geomMode &= ~0x3000u;
        if (!(rdByte(r, tri) & 0x40u)) g_geomMode |= g_viewport.sx >= 0.f ? 0x2000u : 0x1000u;
        const GlVertex saved[3] = { g_vtxBuf[index[0]], g_vtxBuf[index[1]], g_vtxBuf[index[2]] };
        for (int c = 0; c < 3; ++c) {
            GlVertex& v = g_vtxBuf[index[c]];
            v.u = v.u1 = rdBE16S(r, tri + 4u + c * 4u) / 32.f; v.v = v.v1 = rdBE16S(r, tri + 6u + c * 4u) / 32.f;
        }
        pushTri(f, (int)index[0], (int)index[1], (int)index[2]);
        for (int c = 2; c >= 0; --c) g_vtxBuf[index[c]] = saved[c];
    }
}

// G_MV_VIEWPORT: Vp { s16 vscale[4]; s16 vtrans[4]; } en cuartos de pixel; el RSP invierte el eje Y
static void loadViewport(const uint8_t* r, uint32_t a) {
    if (a == 0 || a + 16 > 0x00800000u) return;
    const float sx = rdBE16S(r, a) / 4.f, sy = rdBE16S(r, a+2) / 4.f, tx = rdBE16S(r, a+8) / 4.f, ty = rdBE16S(r, a+10) / 4.f;
    if (sx == 0.f || sy == 0.f) return;
    const float halfW = g_screenW * 0.5f, halfH = g_screenH * 0.5f;
    g_viewport = { sx / halfW, sy / halfH, tx / halfW - 1.f, 1.f - ty / halfH };
}

// G_MODIFYVTX: cambia el color, las coordenadas de textura o la posicion en pantalla de un vertice ya cargado
static void modifyVertex(uint32_t where, uint32_t index, uint32_t value) {
    if (index >= 64u) return;
    GlVertex& v = g_vtxBuf[index];
    if (where == 0x10u) {
        v.r = (value >> 24) / 255.f; v.g = ((value >> 16) & 255u) / 255.f; v.b = ((value >> 8) & 255u) / 255.f; v.a = (value & 255u) / 255.f;
    } else if (where == 0x14u) {
        v.u = v.u1 = (int16_t)(value >> 16) / 32.f; v.v = v.v1 = (int16_t)(value & 0xFFFFu) / 32.f;
    } else if (where == 0x18u || where == 0x1Cu) {
        // XYSCREEN (pixeles en S13.2) y ZSCREEN (0..G_MAXZ en S15.16): sprites sin matriz (motor AKI de lucha libre)
        if (!(v.w > 0.001f)) { v.w = 1.f; v.z = 0.f; }  // vertice detras de la camara: la posicion nueva es la que vale
        if (where == 0x18u) {
            v.x = ((int16_t)(value >> 16) / 4.f / (g_screenW * 0.5f) - 1.f) * v.w;
            v.y = (1.f - (int16_t)(value & 0xFFFFu) / 4.f / (g_screenH * 0.5f)) * v.w;
        } else v.z = std::max(-1.f, std::min(1.f, (int32_t)value / 65536.f / 511.5f - 1.f)) * v.w;
    }
}

static uint32_t g_scissorW0 = 0, g_scissorW1 = 0;  // el ultimo G_SETSCISSOR, para rehacerlo si cambia la resolucion
static void setScissor(uint32_t w0, uint32_t w1) {
    g_scissorW0 = w0; g_scissorW1 = w1;
    auto fraction = [](uint32_t quarterPixels, float size) {
        return (uint16_t)std::lround(std::max(0.f, std::min(1.f, quarterPixels / 4.f / size)) * 65535.f);
    };
    g_scissor = { fraction((w0>>12)&0xFFFu, g_screenW), fraction(w0&0xFFFu, g_screenH),
                  fraction((w1>>12)&0xFFFu, g_screenW), fraction(w1&0xFFFu, g_screenH) };
    g_scissorPx = { (int)((w0>>12)&0xFFFu) / 4, (int)(w0&0xFFFu) / 4, (int)(((w1>>12)&0xFFFu) + 3u) / 4, (int)((w1&0xFFFu) + 3u) / 4 };
}

// Resoluciones propias (Resident Evil 2: 512 o 436 de ancho; Knockout Kings 2000: 480x360, con el recorte acabado en el
// ultimo pixel): la linea entera del recorte da la pantalla. Por debajo de 400 de ancho (Top Gear Hyper-Bike: menus de
// 576x416 y carrera de 288x208, que seguia midiendose como los menus y salia en un cuarto) solo si es el ancho del VI y el
// alto del recorte coincide con las lineas que saca
static bool customScreen(uint32_t right, uint32_t bottom, bool indexed) {
    const uint32_t last = right + 1u == g_colorWidth ? 1u : 0u;
    if (!indexed && g_colorWidth == 640u && g_screenWidth.load() == 640u && right + last == 640u && wideHeight(bottom + last) == bottom + last
        && bottom + last > 300u && bottom + last < 480u) { g_screenW = 640.f; g_screenH = (float)(bottom + last); return true; }
    if (indexed || g_colorWidth == 320u || g_colorWidth == 640u || right + last != g_colorWidth || bottom < 200u) return false;
    const uint32_t rows = g_viRows.load();
    if (g_colorWidth < 400u && (g_colorWidth != g_screenWidth.load() || rows + 8u < bottom + last || rows > bottom + last + 8u)) return false;
    // Si el VI amplia solo una parte del ancho, la pantalla es esa parte (Mario Tennis: menus de 304 columnas en la imagen
    // de 384, con X_SCALE 0x20E; salia una franja negra a la derecha)
    g_screenW = (float)(g_colorWidth == g_screenWidth.load() ? visibleColumns(g_colorWidth) : g_colorWidth);
    g_screenH = (float)(bottom + last);
    return true;
}

// Solo la direccion de una estructura Light (ejes de reflejo)
static void loadVector(const uint8_t* r, uint32_t a, RspLight& out) {
    if (a == 0 || a + 16 > 0x00800000u) return;
    out.x = (float)(int8_t)rdByte(r,a+8); out.y = (float)(int8_t)rdByte(r,a+9); out.z = (float)(int8_t)rdByte(r,a+10);
}

// G_MW_LIGHTCOL: cambia el color de una luz ya cargada (`stride` = separacion entre luces segun el microcodigo)
static void setLightColor(uint32_t offset, uint32_t stride, uint32_t rgba) {
    const uint32_t slot = offset / stride;
    if (slot >= 8u || offset % stride != 0u) return;
    g_lights[slot].r = (rgba >> 24) / 255.f; g_lights[slot].g = ((rgba >> 16) & 255u) / 255.f; g_lights[slot].b = ((rgba >> 8) & 255u) / 255.f;
}

static void loadLight(const uint8_t* r, uint32_t a, int slot) {
    if (slot < 0 || slot >= 8 || a == 0 || a + 16 > 0x00800000u) return;
    g_lights[slot] = { rdByte(r,a)/255.f, rdByte(r,a+1)/255.f, rdByte(r,a+2)/255.f,
                       (float)(int8_t)rdByte(r,a+8), (float)(int8_t)rdByte(r,a+9), (float)(int8_t)rdByte(r,a+10) };
}

// ---- TMEM y comandos de textura -------------------------------------------------------------

static const uint8_t* g_taskRdram = nullptr;  // la de la tarea en curso
static uint64_t hashRdram(const uint8_t* r, uint32_t at, uint32_t bytes);
// Imagenes cuyos pixeles solo estan en la GPU y el juego vuelve a leer: las copias de la pantalla hechas en otras imagenes
// (g_screenCopies) y el framebuffer de la entrega anterior (g_lastFrame). Valen mientras la CPU no escriba en su memoria, que
// es lo que dice la suma (`unhashed`: recien copiada, aun sin sumar). Las copias son dos porque Mario Tennis tiene a la vez
// la de sus barridos (una imagen libre) y otra en la de profundidad, que solo dura la tarea (la cara del cartel REPLAY).
// `background`: hecha con fondos S2DEX (Majora's Mask), que solo la releen fondos
struct GpuImage { uint32_t image = 0, rows = 0, checked = 0; uint64_t hash = 0; bool unhashed = false, valid = false; uint32_t task = 0; bool depth = false, background = false; };
static GpuImage g_screenCopies[2], g_lastFrame;
static GpuImage* screenCopyOf(uint32_t image) {
    for (GpuImage& kept : g_screenCopies) if (image && kept.image == image) return &kept;
    return nullptr;
}
static int screenCopySlot(uint32_t image) {  // la suya, o la que lleva mas tiempo sin copiarse
    if (const GpuImage* kept = screenCopyOf(image)) return (int)(kept - g_screenCopies);
    return g_screenCopies[1].image && g_screenCopies[1].task >= g_screenCopies[0].task ? 0 : g_screenCopies[0].image ? 1 : 0;
}
static uint64_t gpuImageHash(const uint8_t* r, const GpuImage& kept) {  // sin la ultima linea, como imageHash
    return hashRdram(r, kept.image, g_screenWidth.load() * (kept.rows - 1u) * 2u);
}
// El juego carga en la TMEM un trozo del framebuffer que esta dibujando y lo vuelve a pintar (Mario Tennis: los brillos de la
// pelota y de los golpes son rectangulos con la propia pantalla como TEXEL1). La GPU no deja esos pixeles en la RDRAM, de
// donde salian bloques de basura: esas texturas se toman de una copia de la superficie. Por palabra de TMEM se guarda de que
// punto de la pantalla viene su primera fila y de que copia: 0 la que se esta dibujando, 1 y 3 las guardadas, 2 el cuadro
// anterior
struct ScreenLoad { uint32_t image; uint16_t x, y; uint8_t source; };
// Carga de una de esas imagenes. El mismo Mario Tennis pinta asi sus transiciones (el cartel REPLAY y los barridos leen la
// pantalla copiada) y la estela de la repeticion (el cuadro anterior encima, al 14 %): salia lo que hubiera antes en esa
// memoria, como la imagen fantasma del menu
static ScreenLoad gpuImageLoad(const uint8_t* r, GpuImage& kept, uint8_t source) {
    const uint32_t width = g_screenWidth.load();
    if (!kept.image || kept.background || (kept.depth && kept.task != g_parseFrame) || kept.image == g_colorImg || g_colorWidth != width
        || g_loadFrom < kept.image || !r) return {};
    const uint32_t pixel = (g_loadFrom - kept.image) / 2u;
    if (pixel / width >= kept.rows || pixel % width >= (uint32_t)g_screenW) return {};
    if (kept.checked != g_parseFrame) {  // la suma una vez por tarea: una transicion carga cientos de trozos
        kept.checked = g_parseFrame;
        kept.valid = kept.unhashed || gpuImageHash(r, kept) == kept.hash;
    }
    return kept.valid ? ScreenLoad{ kept.image, (uint16_t)(pixel % width), (uint16_t)(pixel / width), source } : ScreenLoad{};
}
static ScreenLoad g_tmemScreen[512];  // image = 0: la palabra trae datos de la RDRAM
// De que imagen de la RDRAM viene cada palabra de TMEM: una copia 1:1 puede cargar despues otra textura para TEXEL1
// (Majora's Mask repone el fondo de la pausa junto a la cobertura guardada)
struct TmemSource { uint32_t addr; uint16_t width; uint8_t siz; };
static TmemSource g_tmemSource[512];
static bool shownImage(uint32_t image);
static void noteTmemLoad(uint32_t word, uint32_t words, bool fromImage) {
    ScreenLoad load{};
    const uint32_t width = g_colorWidth, width_ = g_timgWidth;
    if (fromImage && g_color16 && g_timgSiz == 2u && g_timgWidth == width && (float)width >= g_screenW && g_colorImg != g_depthImg
        && g_colorImg != g_lastDepthImg && g_loadFrom >= g_colorImg) {
        const uint32_t pixel = (g_loadFrom - g_colorImg) / 2u;
        if (pixel % width < (uint32_t)g_screenW && pixel / width < (uint32_t)g_screenH && shownImage(g_colorImg)) load = { g_colorImg, (uint16_t)(pixel % width), (uint16_t)(pixel / width), 0 };
    }
    if (fromImage && !load.image && g_color16 && g_timgSiz == 2u && g_timgWidth == g_screenWidth.load() && g_colorImg != g_depthImg) {
        load = gpuImageLoad(g_taskRdram, g_screenCopies[0], 1);
        if (!load.image) load = gpuImageLoad(g_taskRdram, g_screenCopies[1], 3);
        if (!load.image) load = gpuImageLoad(g_taskRdram, g_lastFrame, 2);
    }
    for (uint32_t i = word; i < 512u && i - word < words; ++i) {
        g_tmemScreen[i] = load;
        g_tmemSource[i] = { g_loadFrom, (uint16_t)width_, (uint8_t)g_timgSiz };
    }
}
// La tesela lee de la pantalla que se esta dibujando
static const ScreenLoad* screenTile(int tile) {
    const TileDesc& t = g_tiles[tile & 7];
    const ScreenLoad& load = g_tmemScreen[t.tmem & 511u];
    return t.fmt == 0 && t.siz == 2 && load.image != 0 && (load.source == 0) == (load.image == g_colorImg) ? &load : nullptr;
}
// Bits de DrawState::screenTex para la unidad `unit` (0 = TEXEL0, 1 = TEXEL1)
static uint8_t screenBits(const ScreenLoad* load, int unit) {
    if (!load) return 0;
    static const uint8_t kBits[4][2] = { { 1, 2 }, { 8, 16 }, { 32, 64 }, { 8 | 128, 16 | 128 } };
    return kBits[load->source][unit];
}

static void tmemCopy(const uint8_t* r, uint32_t src, uint32_t dst, uint32_t bytes, uint8_t yuv = 0) {
    const uint32_t limit = g_tmemBigAt != ~0u ? (uint32_t)sizeof(g_tmem) : 4096u;
    uint8_t* to = yuv ? g_yuv : g_tmem;
    for (uint32_t i = 0; !(i >= bytes) && !(dst + i >= limit); ++i) {
        to[dst + i] = rdByte(r, src + i);
        if (dst + i >= 4096u) continue;
        g_yuvAt[(dst + i) >> 3] = yuv;
        if (!yuv) { g_tmemRaw[(dst + i) >> 3] = 0; g_tmemDxt[(dst + i) >> 3] = 0; }
    }
}

static void loadBlock(const uint8_t* r, uint32_t w0, uint32_t w1) {
    const TileDesc& t = g_tiles[(w1>>24)&7u];
    uint32_t uls = (w0>>12)&0xFFFu, ult = w0&0xFFFu, lrs = (w1>>12)&0xFFFu;  // enteros, no 10.2
    uint32_t src = g_timgAddr + (((ult * g_timgWidth + uls) << g_timgSiz) >> 1);
    // La RDP carga palabras enteras de 64 bits: con menos texels de los que caben, la ultima llega completa
    // (Beetle Adventure Racing pide 250 bytes de una textura de 256 y la ultima fila salia con restos de otra)
    const uint32_t dst = t.tmem * 8u, bytes = ((((lrs + 1u) << g_timgSiz) >> 1) + 7u) & ~7u;
    g_tmemBigAt = ~0u;
    g_loadFrom = src;
    const uint8_t yuv = t.fmt == 1u && g_timgSiz == 2u ? ((w1 & 0xFFFu) == 0u ? 2 : 1) : 0;
    tmemCopy(r, src, dst, bytes, yuv);
    noteTmemLoad(t.tmem, (bytes + 7u) / 8u, false);
    if (yuv) { g_texDirty = true; return; }
    // El muestreador lee las filas impares con las mitades de 32 bits cambiadas. Con dxt la carga ya las cambia y se
    // anulan; con dxt=0 el juego las trae cambiadas del cartucho (logos de Ridge Racer 64, con una linea si y otra no movida)
    if ((w1 & 0xFFFu) == 0u)
        for (uint32_t i = 0; i < bytes && dst + i < 4096u; i += 8u) g_tmemRaw[(dst + i) >> 3] = 1;
    else
        for (uint32_t i = 0; i < bytes && dst + i < 4096u; i += 8u) {
            g_tmemDxt[(dst + i) >> 3] = (uint16_t)(w1 & 0xFFFu);
            g_tmemOdd[(dst + i) >> 3] = (uint8_t)((((i / 8u) * (w1 & 0xFFFu)) >> 11) & 1u);
        }
    g_texDirty = true;
}

static void loadTile(const uint8_t* r, uint32_t w0, uint32_t w1) {
    const TileDesc& t = g_tiles[(w1>>24)&7u];
    uint32_t uls = ((w0>>12)&0xFFFu)>>2, ult = (w0&0xFFFu)>>2, lrs = ((w1>>12)&0xFFFu)>>2, lrt = (w1&0xFFFu)>>2;
    if (!(lrs >= uls) || !(lrt >= ult)) return;
    uint32_t rowBytes = (((lrs - uls + 1u) << g_timgSiz) + 1u) >> 1;
    g_loadFrom = g_timgAddr + (((ult * g_timgWidth + uls) << g_timgSiz) >> 1);
    // En 32 bits (y en YUV) el hardware reparte cada texel entre las dos mitades de TMEM y `line` cuenta solo una
    const uint32_t stride = t.line * (g_timgSiz == 3u || (t.fmt == 1u && g_timgSiz == 2u) ? 16u : 8u);
    const uint32_t end = t.tmem * 8u + (lrt - ult + 1u) * stride;
    g_tmemBigAt = (end > 4096u && end <= sizeof(g_tmem) && stride >= rowBytes / 2u) ? t.tmem : ~0u;
    const uint32_t room = g_tmemBigAt != ~0u ? (uint32_t)sizeof(g_tmem) : 4096u;
    for (uint32_t y = ult; !(y > lrt) && !((y - ult) * stride >= room); ++y)
        tmemCopy(r, g_timgAddr + (((y * g_timgWidth + uls) << g_timgSiz) >> 1), t.tmem * 8u + (y - ult) * stride, rowBytes,
                 t.fmt == 1u && g_timgSiz == 2u ? 1 : 0);
    noteTmemLoad(t.tmem, (lrt - ult + 1u) * stride / 8u, true);
    g_texDirty = true;
}

static void loadTlut(const uint8_t* r, uint32_t w0, uint32_t w1) {
    const TileDesc& t = g_tiles[(w1>>24)&7u];
    const uint32_t uls = (w0>>14)&0x3FFu, ult = (w0>>2)&0x3FFu;
    const uint32_t src = g_timgAddr + (ult * g_timgWidth + uls) * 2u;
    uint32_t count = ((w1>>14)&0x3FFu) + 1u, base = (t.tmem >= 256u) ? t.tmem - 256u : 0u;
    for (uint32_t i = 0; !(i >= count) && !(i >= 256u); ++i) g_tlut[(base + i) & 255u] = rdBE16U(r, src + i * 2u);
    noteTmemLoad(t.tmem, count, false);
    g_texDirty = true;
}

// S2DEX G_OBJ_LOADTXTR: una paleta o un bloque de textura descritos por un uObjTxtr en la RDRAM. Sin la paleta,
// los fondos CI8 de Resident Evil 2 salian negros
static void loadObjectTexture(const uint8_t* r, uint32_t at) {
    if (at == 0 || at + 24u > 0x00800000u) return;
    const uint32_t type = rdBE32(r, at), image = resolveAddr(rdBE32(r, at + 4));
    const uint32_t tmem = rdBE16U(r, at + 8), size = rdBE16U(r, at + 10);
    if (type == 0x00000030u) {  // paleta: posicion en palabras de TMEM (256..511) y numero de colores menos uno
        const uint32_t base = tmem >= 256u ? tmem - 256u : 0u;
        for (uint32_t i = 0; i <= size && i < 256u && image + i * 2u + 2u <= 0x00800000u; ++i)
            g_tlut[(base + i) & 255u] = rdBE16U(r, image + i * 2u);
    } else if (type == 0x00001033u) {  // bloque: tamano en palabras de 64 bits menos uno
        g_tmemBigAt = ~0u;
        tmemCopy(r, image, (tmem & 511u) * 8u, std::min<uint32_t>((size + 1u) * 8u, 4096u));
    } else if (type == 0x00FC1034u) {  // tesela: ancho en palabras y alto en filas, los dos (n << 2) - 1
        const uint32_t height = (rdBE16U(r, at + 12) + 1u) >> 2;
        g_tmemBigAt = ~0u;
        tmemCopy(r, image, (tmem & 511u) * 8u, std::min<uint32_t>(((size + 1u) >> 2) * height * 8u, 4096u));
    }
    g_texDirty = true;
}

static void setTile(uint32_t w0, uint32_t w1) {
    TileDesc& t = g_tiles[(w1>>24)&7u];
    t.fmt = (w0>>21)&7u; t.siz = (w0>>19)&3u; t.line = (w0>>9)&0x1FFu; t.tmem = w0&0x1FFu;
    t.palette = (w1>>20)&0xFu; t.cmt = (w1>>18)&3u; t.maskt = (w1>>14)&0xFu; t.shiftt = (w1>>10)&0xFu;
    t.cms = (w1>>8)&3u; t.masks = (w1>>4)&0xFu; t.shifts = w1&0xFu;
    g_texDirty = true;
}

static void setTileSize(uint32_t w0, uint32_t w1) {
    TileDesc& t = g_tiles[(w1>>24)&7u];
    t.uls = (w0>>12)&0xFFFu; t.ult = w0&0xFFFu; t.lrs = (w1>>12)&0xFFFu; t.lrt = w1&0xFFFu;
    g_texDirty = true;
}

// Dimension y envoltura de un eje a partir de mask y clamp/mirror. Con clamp y un tile mayor que la mascara, la
// repeticion ocurre DENTRO de la zona recortada: se hornea en la textura (mask != 0) y GL solo recorta.
struct TexAxis { int size; uint8_t wrap, mask; bool mirror; };
static TexAxis texAxis(int tileSize, int mask, int cm) {
    if (mask == 0 || mask > 10) return { tileSize, 2, 0, false };
    const int m = 1 << mask;
    if (cm & 2) {
        if (!(tileSize > m)) return { tileSize, 2, 0, false };
        return { tileSize, 2, (uint8_t)mask, (cm & 1) != 0 };
    }
    return { m, (uint8_t)((cm & 1) ? 1 : 0), 0, false };
}
// Texel de TMEM que corresponde a la posicion `i` de la textura
static int texIndex(const TexAxis& a, int i) {
    if (!a.mask) return i;
    const int m = 1 << a.mask, r = i & (m - 1);
    return (a.mirror && (i & m)) ? m - 1 - r : r;
}

static inline uint32_t rgba32(uint32_t r, uint32_t g, uint32_t b, uint32_t a) { return r | (g << 8) | (b << 16) | (a << 24); }
static inline uint32_t from5551(uint16_t c) {
    uint32_t r = (c>>11)&31u, g = (c>>6)&31u, b = (c>>1)&31u;
    return rgba32((r<<3)|(r>>2), (g<<3)|(g>>2), (b<<3)|(b>>2), (c&1u) ? 255u : 0u);
}

namespace {
uint32_t riceCrc32Raw(const uint8_t* data, size_t len, bool invertOut) {
    static uint32_t tbl[256]{};
    static bool init = false;
    if (!init) {
        for (uint32_t i = 0; i < 256; ++i) {
            uint32_t c = i;
            for (int k = 0; k < 8; ++k) c = (c & 1u) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
            tbl[i] = c;
        }
        init = true;
    }
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < len; ++i) crc = tbl[(crc ^ data[i]) & 0xFFu] ^ (crc >> 8);
    return invertOut ? (crc ^ 0xFFFFFFFFu) : crc;
}

static bool g_hdPack = true;  // false en cuanto se sabe que no hay paquete: entonces no se calculan las sumas
bool tryLoadHdTexture(const std::vector<uint32_t>& candidateHashes, TexImage& outImg) {
#ifdef N64_WINDOWS
    static bool s_indexed = false;
    static std::unordered_map<uint32_t, std::wstring> s_hdMap;
    static std::atomic<int> s_loadedCount{ 0 };
    if (!s_indexed) {
        s_indexed = true;
        wchar_t exePath[MAX_PATH]{};
        GetModuleFileNameW(nullptr, exePath, MAX_PATH);
        std::filesystem::path exeDir = std::filesystem::path(exePath).parent_path();
        std::filesystem::path dir = exeDir / L"assets" / L"hires_texture";
        std::error_code ec;
        if (std::filesystem::exists(dir, ec)) {
            for (const auto& entry : std::filesystem::recursive_directory_iterator(dir, ec)) {
                if (!entry.is_regular_file()) continue;
                std::string stem = entry.path().stem().string();
                for (size_t i = 0; i + 8 <= stem.size(); ++i) {
                    bool hexOk = true;
                    for (int k = 0; k < 8; ++k) {
                        char ch = stem[i + k];
                        if (!((ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f') || (ch >= 'A' && ch <= 'F'))) { hexOk = false; break; }
                    }
                    if (hexOk && (i == 0 || stem[i - 1] == '#' || stem[i - 1] == '_')) {
                        uint32_t h = (uint32_t)std::strtoul(stem.substr(i, 8).c_str(), nullptr, 16);
                        if (h != 0) s_hdMap[h] = entry.path().wstring();
                    }
                }
            }
        }
        FILE* f = _wfopen((exeDir / L"hires_status.txt").c_str(), L"w");
        if (f) {
            std::fprintf(f, "Texturas HD indexadas en assets/hires_texture: %zu\n", s_hdMap.size());
            std::fclose(f);
        }
    }
    if (s_hdMap.empty()) { g_hdPack = false; return false; }

    const std::wstring* foundPath = nullptr;
    uint32_t matchedHash = 0;
    for (uint32_t h : candidateHashes) {
        if (!h) continue;
        auto it = s_hdMap.find(h);
        if (it != s_hdMap.end()) { foundPath = &it->second; matchedHash = h; break; }
    }
    if (!foundPath) return false;

    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    IWICImagingFactory* fac = nullptr;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&fac))) || !fac) return false;
    bool ok = false;
    IWICBitmapDecoder* dec = nullptr;
    if (SUCCEEDED(fac->CreateDecoderFromFilename(foundPath->c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &dec)) && dec) {
        IWICBitmapFrameDecode* frame = nullptr;
        if (SUCCEEDED(dec->GetFrame(0, &frame)) && frame) {
            UINT w = 0, h = 0; frame->GetSize(&w, &h);
            IWICFormatConverter* conv = nullptr;
            if (w > 0 && h > 0 && w <= 4096 && h <= 4096 &&
                SUCCEEDED(fac->CreateFormatConverter(&conv)) && conv &&
                SUCCEEDED(conv->Initialize(frame, GUID_WICPixelFormat32bppRGBA, WICBitmapDitherTypeNone, nullptr, 0.f, WICBitmapPaletteTypeCustom))) {
                std::vector<uint32_t> px((size_t)w * h);
                if (SUCCEEDED(conv->CopyPixels(nullptr, w * 4, (UINT)(px.size() * 4), reinterpret_cast<BYTE*>(px.data())))) {
                    outImg.w = (int)w; outImg.h = (int)h; outImg.linear = 1;
                    outImg.rgba = std::move(px);
                    ok = true;
                    int cnt = ++s_loadedCount;
                    if (cnt == 1 || (cnt % 25) == 0) {
                        wchar_t exePath[MAX_PATH]{};
                        GetModuleFileNameW(nullptr, exePath, MAX_PATH);
                        FILE* f = _wfopen((std::filesystem::path(exePath).parent_path() / L"hires_status.txt").c_str(), L"a");
                        if (f) { std::fprintf(f, "Cargadas %d texturas HD en vivo (ultima: %08X -> %ux%u)\n", cnt, matchedHash, w, h); std::fclose(f); }
                    }
                }
            }
            if (conv) conv->Release();
            frame->Release();
        }
        dec->Release();
    }
    fac->Release();
    return ok;
#else
    (void)candidateHashes; (void)outImg; g_hdPack = false; return false;
#endif
}
} // namespace
static uint32_t decodeTexel(const TileDesc& t, uint32_t row, int x, uint32_t flip) {
    auto byteAt = [flip](uint32_t p) -> uint32_t {
        uint32_t f = flip;
        if (f & 0x200u) f = g_tmemOdd[(p & 4095u) >> 3] != ((flip >> 8) & 1u) ? (flip & 15u) : 0u;  // ver rowFlip en resolveTexture
        return g_tmemRead[(p ^ f) & g_tmemReadMask];
    };
    uint32_t v = 0;
    if (t.siz == 0) { uint32_t b = byteAt(row + x/2); v = (x & 1) ? (b & 15u) : (b >> 4); }
    else if (t.siz == 1) v = byteAt(row + x);
    else if (t.siz == 2) v = (byteAt(row + x*2) << 8) | byteAt(row + x*2 + 1);
    else return rgba32(byteAt(row + x*4), byteAt(row + x*4 + 1), byteAt(row + x*4 + 2), byteAt(row + x*4 + 3));
    switch (t.fmt) {
        case 1: {  // YUV (fondos de los menus de Vigilante 8): cada pareja de texeles es U Y0 V Y1
            const uint32_t pair = row + (uint32_t)(x & ~1) * 2u;
            const float l = (float)byteAt(row + x*2 + 1), cb = (float)byteAt(pair) - 128.f, cr = (float)byteAt(pair + 2) - 128.f;
            auto clip = [](float c) { return (uint32_t)std::min(255.f, std::max(0.f, c + 0.5f)); };
            return rgba32(clip(l + 1.371f * cr), clip(l - 0.336f * cb - 0.698f * cr), clip(l + 1.732f * cb), 255u);
        }
        case 2: {
            const uint16_t c = g_tlut[(t.siz == 0 ? t.palette * 16u + v : v) & 255u];
            if (tlutType() == 3u) return rgba32(c >> 8, c >> 8, c >> 8, c & 255u);
            return from5551(c);
        }
        case 3: {
            if (t.siz == 0) { uint32_t i = (v >> 1) * 255u / 7u; return rgba32(i, i, i, (v & 1u) ? 255u : 0u); }
            if (t.siz == 1) { uint32_t i = (v >> 4) * 17u; return rgba32(i, i, i, (v & 15u) * 17u); }
            return rgba32(v >> 8, v >> 8, v >> 8, v & 255u);
        }
        case 4: {
            if (t.siz == 0) { uint32_t i = v * 17u; return rgba32(i, i, i, i); }
            return rgba32(v, v, v, v);
        }
        default: {
            if (t.siz == 2) return from5551((uint16_t)v);
            return v;
        }
    }
}

struct TexSpan { float s0, s1, t0, t1; };
// `limitW` / `limitH`: texeles que se toman como mucho del tile (ver flatReach)
static int resolveTexture(int tile, bool point = false, const TexSpan* span = nullptr, int limitW = 0, int limitH = 0) {
    TileDesc t = g_tiles[tile & 7];
    // Con la paleta activada (G_SETOTHERMODE_H, TEXTLUT) la consola pasa por la TLUT todo texel de 4 u 8 bits, diga lo que
    // diga el formato del tile: Bio F.R.E.A.K.S. dibuja sus letras CI4 con un tile marcado IA4 y salian a trozos
    if (t.siz <= 1u && tlutType() >= 2u) t.fmt = 2;
    int srcW = std::max(1, ((int)t.lrs - (int)t.uls) / 4 + 1);
    int srcH = std::max(1, ((int)t.lrt - (int)t.ult) / 4 + 1);
    // Sin clamp y con mascara de mas de 10 bits el tamano del tile no recorta nada (Pokemon Puzzle League pinta sus
    // fondos con un tile de 1x1): la extension la dan las coordenadas del rectangulo
    if (span && t.masks > 10 && !(t.cms & 2)) srcW = std::max(srcW, std::min(1024, (int)std::ceil(std::max(span->s0, span->s1))));
    if (span && t.maskt > 10 && !(t.cmt & 2)) srcH = std::max(srcH, std::min(1024, (int)std::ceil(std::max(span->t0, span->t1))));
    if (limitW > 0) srcW = std::min(srcW, limitW);
    if (limitH > 0) srcH = std::min(srcH, limitH);
    const TexAxis as = texAxis(srcW, t.masks, t.cms), at = texAxis(srcH, t.maskt, t.cmt);
    int w = as.size, h = at.size;
    const uint32_t rowBytes = (((uint32_t)srcW << t.siz) + 1u) >> 1;
    uint32_t stride = t.line * (t.siz == 3 || (t.fmt == 1u && t.siz == 2u) ? 16u : 8u);
    if (stride == 0) stride = (rowBytes + 7u) & ~7u;
    g_tmemReadMask = g_tmemBigAt == t.tmem ? (uint32_t)sizeof(g_tmem) - 1u : 4095u;
    const uint8_t yuv = t.fmt == 1u && t.siz == 2u ? g_yuvAt[t.tmem & 511u] : 0;
    g_tmemRead = yuv ? g_yuv : g_tmem;
    if (srcW * srcH > 128 * 128) {
        srcH = std::max(1, std::min(srcH, (int)((g_tmemReadMask + 1u) / std::max(1u, stride))));
        // Con mascara y sin clamp el alto lo da la mascara, no el tile (rotulos de World Driver, en espejo cada 64 filas
        // con un tile de 609x49: recortados a 26 filas salian como ruido)
        if (!at.mask && !(t.maskt && t.maskt <= 10u && !(t.cmt & 2))) h = srcH;
    }
    // Un rectangulo solo lee su trozo. ISS 64 pinta letras y casillas de 16x16 con una mascara de 512 en espejo: se
    // decodificaba 1 MB por cada una. Se toma solo la ventana que se lee, ya repetida o reflejada
    auto window = [](float c0, float c1, uint8_t wrap, int& from, int& size) {
        const float lo = std::floor(std::min(c0, c1)) - 1.f, hi = std::ceil(std::max(c0, c1)) + 1.f;
        if (size < (wrap == 2 ? 1024 : 256) || !(hi - lo <= size / 4)) return false;
        from = (int)lo; size = (int)(hi - lo); return true;
    };
    int fromS = 0, fromT = 0;
    const int periodS = w, periodT = h;
    const bool cutS = span && window(span->s0, span->s1, as.wrap, fromS, w);
    const bool cutT = span && window(span->t0, span->t1, at.wrap, fromT, h);
    g_texFromS = fromS; g_texFromT = fromT;
    g_texW = (float)w; g_texH = (float)h;
    uint8_t wrapS = cutS ? 2 : as.wrap, wrapT = cutT ? 2 : at.wrap;
    if (span && !cutS && std::min(span->s0, span->s1) > -0.5f && std::max(span->s0, span->s1) < w + 0.5f) wrapS = 2;
    if (span && !cutT && std::min(span->t0, span->t1) > -0.5f && std::max(span->t0, span->t1) < h + 0.5f) wrapT = 2;

    const uint8_t linear = (!point && linearFilter() && cycleType() != 2u) ? 1 : 0;
    uint64_t key = 1469598103934665603ull;
    auto mix = [&key](uint32_t v) { key ^= v; key *= 1099511628211ull; };
    mix(t.fmt); mix(t.siz); mix((uint32_t)w); mix((uint32_t)h); mix(wrapS); mix(wrapT); mix(linear);
    mix(as.mask * 2u + as.mirror); mix(at.mask * 2u + at.mirror);
    // Con mascara y sin clamp la textura lee mas alla del tamano del tile (World Driver pinta rotulos de 152 texeles con
    // un tile de 39): la clave de la cache cubre todo lo que se decodifica, o se reutilizaba un trozo que empezaba igual
    const uint32_t keyBytes = std::max(rowBytes, std::min((((uint32_t)w << t.siz) + 1u) >> 1, stride));
    const int keyRows = std::max(srcH, std::min(h, (int)(4096u / std::max(1u, stride))));
    const bool cut = cutS || cutT;
    if (!cut)
        for (int y = 0; !(y >= keyRows); ++y)
            for (uint32_t x = 0; !(x >= keyBytes); ++x) mix(g_tmemRead[(t.tmem * 8u + y * stride + x) & g_tmemReadMask]);
    const uint32_t swapped = (t.siz == 3 ? 8u : 4u);
    const bool preSwapped = yuv ? yuv == 2 : g_tmemRaw[t.tmem & 511u] != 0;
    if (preSwapped) mix(swapped);
    // Los cambios de la carga y los de la lectura solo se anulan si las lineas del LoadBlock son las del tile. Conker carga
    // en un bloque el color y detras su mascara I4, de linea cuatro veces mas corta: la mascara salia a rayas. Ahi el
    // cambio va palabra a palabra: la linea en que se cargo contra la fila que se lee
    const uint32_t loadDxt = g_tmemDxt[t.tmem & 511u], lineWords = t.line * (t.siz == 3u ? 2u : 1u);
    const bool relined = !yuv && loadDxt != 0u && lineWords != 0u && (uint32_t)std::abs((int)(lineWords * loadDxt) - 2048) >= lineWords;
    if (relined)
        for (uint32_t y = 0; y * stride < 4096u && y < 256u; ++y) mix(0x200u + g_tmemOdd[(t.tmem + y * stride / 8u) & 511u]);
    auto rowFlip = [&](int line) -> uint32_t {  // para decodeTexel
        if (relined) return 0x200u | swapped | ((uint32_t)(line & 1) << 8);
        return preSwapped && (line & 1) ? swapped : 0u;
    };
    std::vector<uint32_t> part;  // la ventana: corta, se decodifica siempre y entra entera en la clave
    if (cut) {
        auto fold = [](int i, int n, uint8_t wrap) {  // posicion dentro de la mascara: repetida (0), en espejo (1) o recortada (2)
            if (wrap == 2) return std::min(std::max(i, 0), n - 1);
            const int period = wrap == 1 ? 2 * n : n, m = ((i % period) + period) % period;
            return m < n ? m : period - 1 - m;
        };
        part.resize((size_t)w * h);
        for (int y = 0; !(y >= h); ++y) {
            const int line = cutT ? (at.wrap == 2 ? texIndex(at, fold(fromT + y, periodT, 2)) : fold(fromT + y, periodT, at.wrap)) : texIndex(at, y);
            const uint32_t row = t.tmem * 8u + (uint32_t)line * stride;
            const uint32_t flip = rowFlip(line);
            for (int x = 0; !(x >= w); ++x) {
                const int column = cutS ? (as.wrap == 2 ? texIndex(as, fold(fromS + x, periodS, 2)) : fold(fromS + x, periodS, as.wrap)) : texIndex(as, x);
                part[(size_t)y * w + x] = decodeTexel(t, row, column, flip);
                mix(part[(size_t)y * w + x]);
            }
        }
    }
    if (t.fmt == 2) {
        uint32_t first = (t.siz == 0) ? t.palette * 16u : 0u, n = (t.siz == 0) ? 16u : 256u;
        for (uint32_t i = 0; !(i >= n); ++i) mix(g_tlut[(first + i) & 255u]);
        mix(tlutType());
    }
    auto hit = g_texCache.find(key);
    if (hit != g_texCache.end()) { g_textures[hit->second - 1].lastFrame = g_parseFrame; return hit->second; }
    if (g_texFree.empty() && g_textures.size() >= MAX_TEXTURES) return 0;

    TexImage img{ w, h, wrapS, wrapT, linear, std::vector<uint32_t>((size_t)w * h), key, ++g_texVersion, g_parseFrame };

    std::vector<uint32_t> hashes;
    if (g_hdPack && !cut) {
        const uint32_t alignedBytes = (rowBytes + 3u) & ~3u;
        const uint32_t loadBytes = std::max(alignedBytes, stride);
        std::vector<uint8_t> tmemBE((size_t)srcH * alignedBytes, 0);
        std::vector<uint8_t> tmemUnswapBE((size_t)srcH * alignedBytes, 0);
        std::vector<uint8_t> tmemUnswapLE((size_t)srcH * alignedBytes, 0);
        for (int y = 0; !(y >= srcH); ++y) {
            const uint32_t rowBase = t.tmem * 8u + (uint32_t)y * stride;
            for (uint32_t x = 0; !(x >= alignedBytes); ++x) {
                uint8_t bRaw = (x < rowBytes) ? g_tmem[(rowBase + x) & g_tmemReadMask] : 0;
                uint32_t sx = (y & 1) ? (x ^ 4u) : x;
                uint8_t bUnswap = (sx < rowBytes) ? g_tmem[(rowBase + sx) & g_tmemReadMask] : 0;
                tmemBE[(size_t)y * alignedBytes + x] = bRaw;
                tmemUnswapBE[(size_t)y * alignedBytes + x] = bUnswap;
                uint32_t leX = x ^ 3u;
                uint32_t leSx = (y & 1) ? (leX ^ 4u) : leX;
                tmemUnswapLE[(size_t)y * alignedBytes + x] = (leSx < rowBytes) ? g_tmem[(rowBase + leSx) & g_tmemReadMask] : 0;
            }
        }

        hashes.push_back(riceCrc32Raw(tmemUnswapLE.data(), tmemUnswapLE.size(), false));
        hashes.push_back(riceCrc32Raw(tmemUnswapLE.data(), tmemUnswapLE.size(), true));
        hashes.push_back(riceCrc32Raw(tmemUnswapBE.data(), tmemUnswapBE.size(), false));
        hashes.push_back(riceCrc32Raw(tmemUnswapBE.data(), tmemUnswapBE.size(), true));
        hashes.push_back(riceCrc32Raw(tmemBE.data(), tmemBE.size(), false));
        hashes.push_back(riceCrc32Raw(tmemBE.data(), tmemBE.size(), true));

        if (t.fmt == 2) {
            const uint32_t first = (t.siz == 0) ? t.palette * 16u : 0u;
            const uint32_t n = (t.siz == 0) ? 16u : 256u;
            std::vector<uint8_t> palBE(n * 2u), palLE(n * 2u);
            for (uint32_t i = 0; i < n; ++i) {
                uint16_t c = g_tlut[(first + i) & 255u];
                palBE[i * 2u] = (uint8_t)(c >> 8);
                palBE[i * 2u + 1u] = (uint8_t)(c & 0xFFu);
                palLE[(i * 2u) ^ 2u] = (uint8_t)(c & 0xFFu);
                palLE[((i * 2u) + 1u) ^ 2u] = (uint8_t)(c >> 8);
            }
            hashes.push_back(riceCrc32Raw(palLE.data(), palLE.size(), false));
            hashes.push_back(riceCrc32Raw(palBE.data(), palBE.size(), false));
        }
    }

    if (cut) img.rgba = std::move(part);  // un paquete HD sustituye texturas enteras, no ventanas
    else if (!tryLoadHdTexture(hashes, img)) {
        for (int y = 0; !(y >= h); ++y) {
            const int line = texIndex(at, y);
            const uint32_t row = t.tmem * 8u + (uint32_t)line * stride;
            const uint32_t flip = rowFlip(line);
            for (int x = 0; !(x >= w); ++x) img.rgba[(size_t)y * w + x] = decodeTexel(t, row, texIndex(as, x), flip);
        }
    }
    int id;
    g_texBytes += img.rgba.size() * 4u;
    {
        std::lock_guard<std::mutex> lk(g_triMutex);
        if (g_texFree.empty()) { g_textures.push_back(std::move(img)); id = (int)g_textures.size(); }
        else { id = g_texFree.back(); g_texFree.pop_back(); g_textures[id - 1] = std::move(img); }
    }
    g_texCache[key] = id;
    return id;
}
static std::vector<GlVertex> g_listVerts;     // lo dibujado por la ultima lista del RDP: se antepone a la tarea grafica siguiente
static std::vector<DrawBatch> g_listBatches;

// Ranuras de textura que usa algo aun sin pintar: la entrega que el hilo GL no ha recogido, los cuadros que el VI no ha
// mostrado y la lista del RDP pendiente. Un cuadro repartido en muchas tareas (alineacion de ISS 64) usa texturas de hace
// mas de dos tareas; descartadas, sus rectangulos salian como cajas blancas. Con g_triMutex tomado
static std::vector<bool> queuedTextures() {
    std::vector<bool> used(g_textures.size() + 1u, false);
    auto mark = [&used](const std::vector<DrawBatch>& batches) {
        for (const DrawBatch& b : batches)
            for (int slot : { b.st.tex, b.st.tex1 }) if (slot > 0 && (size_t)slot < used.size()) used[slot] = true;
    };
    if (g_takenSeq != g_submitSeq) mark(g_submittedBatches);
    for (const MemoryFrame& m : g_memFrames) if (m.pending) mark(m.batches);
    mark(g_listBatches);
    return used;
}

static void trimTextureCache() {
    const bool forced = g_trimRequested.exchange(false);
    if (!forced && g_texBytes <= TEXTURE_BUDGET && g_texCache.size() < MAX_TEXTURES - 256) return;
    const size_t targetBytes = forced ? TEXTURE_BUDGET / 4 : TEXTURE_BUDGET * 3 / 4, targetCount = MAX_TEXTURES * 3 / 4;
    std::vector<std::pair<uint32_t, int>> old;  // {ultimo cuadro, id}
    for (const auto& entry : g_texCache) {
        const TexImage& im = g_textures[entry.second - 1];
        if (g_parseFrame - im.lastFrame > 2u) old.push_back({ im.lastFrame, entry.second });
    }
    std::sort(old.begin(), old.end());
    size_t freed = 0;
    std::lock_guard<std::mutex> lk(g_triMutex);
    const std::vector<bool> queued = queuedTextures();
    for (const auto& candidate : old) {
        if (g_texBytes <= targetBytes && g_texCache.size() <= targetCount) break;
        if (queued[candidate.second]) continue;
        TexImage& im = g_textures[candidate.second - 1];
        g_texBytes -= im.rgba.size() * 4u;
        g_texCache.erase(im.key);
        std::vector<uint32_t>().swap(im.rgba);
        im.version = 0;
        g_texFree.push_back(candidate.second);
        ++freed;
    }
    if (freed) {
        ++g_evictions;
        RCP_LOGI("RCP cache: %zu texturas descartadas, quedan %zu (%zu KB)", freed, g_texCache.size(), g_texBytes >> 10);
    }
}

// Entradas del combinador de un ciclo (0 o 1): color A,B,C,D y alfa A,B,C,D
struct CombinerInputs { uint32_t a, b, c, d, aa, ab, ac, ad; };
static CombinerInputs combinerInputs(uint32_t c0, uint32_t c1, int cycle) {
    if (cycle == 0) return { (c0>>20)&15u, (c1>>28)&15u, (c0>>15)&31u, (c1>>15)&7u, (c0>>12)&7u, (c1>>12)&7u, (c0>>9)&7u, (c1>>9)&7u };
    return { (c0>>5)&15u, (c1>>24)&15u, c0&31u, (c1>>6)&7u, (c1>>21)&7u, (c1>>3)&7u, (c1>>18)&7u, c1&7u };
}

static bool combinerUsesTexel(uint32_t c0, uint32_t c1, int cycles) {
    auto tx = [](uint32_t s) { return s == 1u || s == 2u; };
    for (int k = 0; k < cycles; ++k) {
        const CombinerInputs i = combinerInputs(c0, c1, k);
        if (tx(i.a) || tx(i.b) || tx(i.c) || tx(i.d) || i.c == 8u || i.c == 9u || tx(i.aa) || tx(i.ab) || tx(i.ac) || tx(i.ad)) return true;
    }
    return false;
}

// El combinador lee la fuente `src` (la entrada C de color puede leer ademas su alfa, `mulAlpha`)
static bool combinerUses(uint32_t c0, uint32_t c1, int cycles, uint32_t src, uint32_t mulAlpha) {
    for (int k = 0; k < cycles; ++k) {
        const CombinerInputs i = combinerInputs(c0, c1, k);
        if (i.a == src || i.b == src || i.c == src || i.c == mulAlpha || i.d == src || i.aa == src || i.ab == src || i.ac == src || i.ad == src) return true;
    }
    return false;
}

// Mezclador "entrada x factor + memoria x 1" (G_RM_ADD): el color se suma a lo que hay. Devuelve de donde sale el factor
// (0 = alfa del combinador, 1 = alfa del color de niebla, 2 = alfa del vertice) o -1 si la mezcla es otra
static int addBlendFactor() {
    if (!(g_otherL & 0x4000u) || cycleType() >= 2u) return -1;
    const uint32_t k = cycleType() == 1u ? 0u : 2u;  // manda el ultimo ciclo
    if (((g_otherL >> (28u + k)) & 3u) != 0u || ((g_otherL >> (20u + k)) & 3u) != 1u || ((g_otherL >> (16u + k)) & 3u) != 2u) return -1;
    const uint32_t a = (g_otherL >> (24u + k)) & 3u;
    return a == 3u ? -1 : (int)a;
}

// Mezclador con los colores cambiados de sitio y el alfa del combinador (memoria x A_IN + entrada x B): la memoria es la
// que se multiplica por el alfa. Devuelve 4 (B = 1 - A_IN), 5 (B = 1) o 0 si la mezcla es otra. Vigilante 8 2nd Offense
// abre asi el hueco de sus explosiones con una textura de color cero y alfa 1 en el fondo; al reves salian cuadros negros
static int memoryFirstBlend() {
    if (!(g_otherL & 0x4000u) || cycleType() >= 2u) return 0;
    const uint32_t k = cycleType() == 1u ? 0u : 2u;  // manda el ultimo ciclo
    if (((g_otherL >> (28u + k)) & 3u) != 1u || ((g_otherL >> (24u + k)) & 3u) != 0u || ((g_otherL >> (20u + k)) & 3u) != 0u) return 0;
    const uint32_t b = (g_otherL >> (16u + k)) & 3u;
    return b == 0u ? 4 : b == 2u ? 5 : 0;
}

// Estado de dibujo comun (sin profundidad, culling ni textura), con lo que no influye puesto a cero para
// que las primitivas vecinas compartan lote
static DrawState rdpState() {
    DrawState st{};
    const uint32_t cyc = cycleType();
    if (cyc == 2u) {  // copia: el texel va directo a pantalla, con recorte por alfa si se pide
        st.cycle = 2; st.alphaTest = (g_otherL & 3u) != 0u;
        return st;
    }
    st.cycle = (cyc == 1u) ? 1 : 0;
    const int cycles = st.cycle + 1;
    st.cc0 = g_cc0; st.cc1 = g_cc1;
    if (combinerUses(g_cc0, g_cc1, cycles, 3u, 10u)) st.prim = g_primColor;
    if (combinerUses(g_cc0, g_cc1, cycles, 5u, 12u)) st.env = g_envColor;
    st.blend = (g_otherL & 0x4000u) != 0;                                        // FORCE_BL (superficies translucidas)
    const int add = addBlendFactor();
    if (st.blend) {
        // Mezcla "entrada x 0 + memoria x 1": el color no cambia (como mucho la profundidad). Shadows of the Empire
        // pasa asi un rectangulo por encima de cada linea de texto y salian barras blancas
        const uint32_t k = st.cycle == 1 ? 0u : 2u;  // manda el ultimo ciclo: bits 24/20/16 (2o) o 26/22/18 (1 ciclo)
        if (((g_otherL >> (24u + k)) & 3u) == 3u && ((g_otherL >> (20u + k)) & 3u) == 1u && ((g_otherL >> (16u + k)) & 3u) == 2u) st.blend = 2;
        // World Driver Championship suma asi el reflejo del cielo sobre los coches, al 24 % (alfa de niebla); mezclado por
        // el alfa de la textura los tapaba enteros
        else if (add >= 0) st.blend = 3;
        else if (const int first = memoryFirstBlend()) st.blend = first;
        // Con el color de entrada en las dos ramas (G_RM_OPA_SURF) sale ese color sea cual sea el alfa: es opaco. El cesped
        // de NFL Quarterback Club 2001 va asi con alfa 0 y no se veia. El alfa con ruido (fundidos) sigue mezclando
        else if (((g_otherL >> (28u + k)) & 3u) == 0u && ((g_otherL >> (20u + k)) & 3u) == 0u && (g_otherL & 3u) != 3u) st.blend = 0;
        // Niebla en un solo ciclo (G_RM_FOG_SHADE_A sin pasada de mezcla: niebla x alfa + entrada x (1 - eso)): tampoco
        // lee la memoria, es opaca. Dark Rift pinta asi el suelo, con alfa 0 cerca de la camara: mezclado no se veia y
        // debajo quedaban los restos de los cuadros anteriores
        else if (st.cycle == 0 && (g_otherL >> 30) == 3u && (((g_otherL >> 26) & 3u) == 1u || ((g_otherL >> 26) & 3u) == 2u) &&
            ((g_otherL >> 22) & 3u) == 0u && ((g_otherL >> 18) & 3u) == 0u && (g_otherL & 3u) != 3u) st.blend = 0;
    }
    // CVG_X_ALPHA o comparacion de alfa. Con ALPHA_CVG_SEL y sin CVG_X_ALPHA el alfa que se compara es la cobertura, no el
    // del combinador: no recorta. Hot Wheels Turbo Racing pinta pista y coches opacos asi, con el alfa a 0 (es la niebla)
    // La comparacion con umbral usa el alfa del color de mezcla: con 0 pasa todo. El cielo de Top Gear Rally va asi con
    // alfa 0 en los vertices y no se veia
    const bool threshold = (g_otherL & 3u) == 1u && !(g_otherL & 0x2000u) && (g_blendColor & 255u) != 0;
    st.alphaTest = !st.blend && ((g_otherL & 0x1000u) != 0 || threshold);
    // Sumando con un factor que no es el alfa del combinador, los texeles transparentes solo los quita la prueba de alfa
    if (add > 0 && ((g_otherL & 0x1000u) != 0 || threshold)) st.alphaTest = 2;
    // CVG_X_ALPHA mezclando y escribiendo Z: con alfa casi nulo la cobertura sale 0 y el RDP no escribe color ni Z. Hydro
    // Thunder pinta asi arboles y carteles; sin recorte su rectangulo entero tapaba lo de detras y se veia el cielo
    if (st.blend && (g_otherL & 0x1020u) == 0x1020u) st.alphaTest = 2;
    // Niebla del mezclador (primer ciclo): P = color de niebla, factor = alfa del vertice o de la propia niebla
    const uint32_t p = (g_otherL >> 30) & 3u, a = (g_otherL >> 26) & 3u;
    if (p == 3u && (a == 1u || a == 2u)) { st.fog = a == 2u ? 1 : 2; st.fogColor = g_fogColor; }
    // Mezcla "entrada x alfa de niebla + memoria x (1 - eso)": manda el alfa del color de niebla, no el del combinador.
    // Bomberman 64 funde la pantalla asi (rectangulo opaco encima); con el alfa del combinador quedaba negra, blanca o azul
    if (st.blend == 1 && !st.fog) {
        const uint32_t k = st.cycle == 1 ? 0u : 2u;
        if (((g_otherL >> (28u + k)) & 3u) == 0u && ((g_otherL >> (24u + k)) & 3u) == 1u &&
            ((g_otherL >> (20u + k)) & 3u) == 1u && ((g_otherL >> (16u + k)) & 3u) == 0u) { st.fog = 3; st.fogColor = g_fogColor; }
        // Con los colores cambiados de sitio (memoria x alfa de niebla + entrada x (1 - eso)) manda lo que falta hasta 1.
        // World Driver Championship repasa asi el marco de la pantalla con alfa 255, que no cambia nada, y salia un cerco
        // del color de lo ultimo dibujado
        else if (((g_otherL >> (28u + k)) & 3u) == 1u && ((g_otherL >> (24u + k)) & 3u) == 1u &&
            ((g_otherL >> (20u + k)) & 3u) == 0u && ((g_otherL >> (16u + k)) & 3u) == 0u) { st.fog = 3; st.fogColor = g_fogColor ^ 0xFFu; }
    }
    if (st.blend == 3 && add > 0 && !st.fog) { st.fog = add == 1 ? 3 : 4; st.fogColor = g_fogColor; }
    // Color de niebla x factor (alfa de la niebla o del vertice) + memoria x (1 - eso) en el ciclo que mezcla: el color del
    // combinador no interviene. NFL Quarterback Club 99 pinta asi las sombras de los jugadores; salian negras y macizas
    if (st.blend == 1) {
        const uint32_t k = st.cycle == 1 ? 0u : 2u;
        const uint32_t factor = (g_otherL >> (24u + k)) & 3u;
        if (((g_otherL >> (28u + k)) & 3u) == 3u && (factor == 1u || factor == 2u) &&
            ((g_otherL >> (20u + k)) & 3u) == 1u && ((g_otherL >> (16u + k)) & 3u) == 0u) { st.fog = factor == 1u ? 5 : 6; st.fogColor = g_fogColor; }
    }
    const CombinerInputs first = combinerInputs(g_cc0, g_cc1, 0), second = combinerInputs(g_cc0, g_cc1, 1);
    if (first.c == 14u || first.ac == 6u || (cycles == 2 && (second.c == 14u || second.ac == 6u))) st.primLod = g_primLod;
    // Gauntlet Legends multiplica paredes y decorado por la escala de la clave de croma (entrada C 6): sin ella, negros
    if (first.c == 6u || (cycles == 2 && second.c == 6u)) st.keyScale = g_keyScale;
    if (first.b == 6u || (cycles == 2 && second.b == 6u)) st.keyCenter = g_keyCenter;
    if (first.b == 7u || first.c == 15u || (cycles == 2 && (second.b == 7u || second.c == 15u))) st.convert = g_convert & 0x3FFFFu;
    return st;
}

// El combinador lee la segunda tesela: TEXEL1 (entradas 2 de color o alfa, o su alfa como factor, 9) en el primer ciclo;
// en el segundo el RDP cambia los texeles y es TEXEL0 (1 y 8). Sin ese cambio, el texto de Top Gear Rally eran barras
static bool combinerUsesTexel1(uint32_t c0, uint32_t c1, int cycles) {
    for (int k = 0; k < cycles; ++k) {
        const CombinerInputs i = combinerInputs(c0, c1, k);
        const uint32_t s = k == 0 ? 2u : 1u, sa = k == 0 ? 9u : 8u;
        if (i.a == s || i.b == s || i.c == s || i.c == sa || i.d == s || i.aa == s || i.ab == s || i.ac == s || i.ad == s) return true;
    }
    return false;
}

// Con LOD de textura, sin niveles de mipmap y sin textura de detalle, el RDP lee la misma tesela como TEXEL0 y TEXEL1.
// Chopper Attack dibuja asi el terreno con un combinador de dos ciclos que solo conserva TEXEL1: con la tesela siguiente
// (sin configurar) salia negro
static bool singleTile(uint32_t level) { return (g_otherH & 0x10000u) != 0 && level == 0 && (g_otherH & 0x40000u) == 0; }

static float shiftScale(int s) { return s == 0 ? 1.f : (s <= 10 ? 1.f / (float)(1 << s) : (float)(1 << (16 - s))); }

static bool shownImage(uint32_t image) {  // una direccion desde la que el VI ha leido hace poco
    for (const auto& origin : g_shownOrigins) { const uint32_t at = origin.load(); if (at >= image && at - image < 0x1000u) return true; }
    return false;
}

// El juego guarda lo que hay en pantalla en la RDRAM y luego lo repone o lo tine (Vigilante 8 2nd Offense en sus menus). La
// GPU no lo deja alli, asi que desde la primera vez los rectangulos de las pantallas sin triangulos se escriben ademas en la RDRAM
static bool g_mirrorScreen = false, g_screenTris = false, g_lastScreenTris = false;
static uint32_t g_imageTris = 0;  // triangulos 3D (o repuestos) en la imagen de color actual
static bool g_imageCovered = false;  // un relleno la ha tapado entera: lo dibujado en ella se basta solo

// Imagen de 8 bits (indices de paleta): el VI no la puede mostrar, solo se escribe en la RDRAM
static bool g_color8 = false;

static bool g_scratchClearDepth = true;  // imagen de color o Z nueva: la profundidad de rasterScratch empieza en limpio

// Imagen diminuta que el VI nunca muestra (una textura que el juego prepara: Conker usa 64x64): aqui solo hay una
// superficie y lo dibujado alli salia como un recuadro en la esquina de la pantalla. Sus triangulos se rasterizan en la
// RDRAM (rasterScratch). Tambien las de menos de media pantalla: Vigilante 8 2nd Offense dibuja en una de 300x140, con
// pantalla de 640, los coches de sus menus, y los cuadros salian vacios
static bool scratchImage() {
    const uint32_t screen = g_screenWidth.load();
    if (!g_colorImg || !g_colorWidth || g_colorWidth >= screen || (g_colorWidth > 128u && g_colorWidth * 2u >= screen)) return false;
    return !shownImage(g_colorImg);
}

// Triangulos planos a escala 1:1 y en pixeles enteros (imagenes en 2D hechas con triangulos): la consola muestrea en la
// esquina de cada pixel y no pasa del ultimo texel que cubren; al ampliar, el filtro bilineal si leia el siguiente.
// Knockout Kings 2000 parte sus retratos de 73x66 en franjas de 26 filas y la ultima acababa en una linea de ruido
// Devuelve cuantos texeles usa el eje (0 = no es el caso y se toma el tile entero)
static int flatReach(const float pos[3], const float tex[3], int size) {
    float low = tex[0], high = tex[0];
    for (int i = 1; i < 3; ++i) { low = std::min(low, tex[i]); high = std::max(high, tex[i]); }
    if (!(low > -0.5f && low < 0.5f) || !(high > 0.5f && high < (float)size - 0.5f)) return 0;
    for (int i = 0; i < 3; ++i) {
        if (std::fabs(pos[i] - std::round(pos[i])) > 0.1f) return 0;
        for (int k = i + 1; k < 3; ++k) {
            const float d = pos[k] - pos[i], dt = tex[k] - tex[i];
            // Los vertices que comparten este eje llevan el mismo texel; los demas, un texel por pixel
            if (std::fabs(d) < 0.1f) { if (std::fabs(dt) > 0.1f) return 0; }
            else if (std::fabs(dt - d) > 0.1f) return 0;
        }
    }
    const int reach = (int)std::lround(high);
    return std::fabs(high - (float)reach) < 0.1f ? reach : 0;
}

static void appendVerts(FrameBuild& f, DrawState st, const GlVertex* v, int n, const Scissor& scissor) {
    if (g_color8 || scratchImage()) return;
    st.scissor = scissor;
    if (!st.zMask) g_drawImage = g_paintImage = g_colorImg ? g_colorImg : g_lastColorImg;
    if (f.batches.empty() || !(f.batches.back().st == st))
        f.batches.push_back({ (GLint)f.verts.size(), 0, st });
    f.verts.insert(f.verts.end(), v, v + n);
    f.batches.back().count += n;
}

// El RSP recorta los triangulos al volumen de vision (ensanchado por la razon de recorte): fuera de ahi no pintan aunque la
// tijera sea mayor. Mario Kart 64 abre la demo y las carreras con una ventana que crece desde el centro sobre blanco
static Scissor clipToViewport(Scissor s) {
    const float rx = std::fabs(g_viewport.sx) * g_clipRatio, ry = std::fabs(g_viewport.sy) * g_clipRatio;
    auto part = [](float v) { return (uint16_t)std::lround(std::max(0.f, std::min(1.f, v)) * 65535.f); };
    s.x0 = std::max(s.x0, part((1.f + g_viewport.tx - rx) * 0.5f)); s.x1 = std::min(s.x1, part((1.f + g_viewport.tx + rx) * 0.5f));
    s.y0 = std::max(s.y0, part((1.f - g_viewport.ty - ry) * 0.5f)); s.y1 = std::min(s.y1, part((1.f - g_viewport.ty + ry) * 0.5f));
    return s;
}

static void rasterScratch(const DrawState& st, const GlVertex* v);

static void pushTri(FrameBuild& f, int i0, int i1, int i2) {
    if (!(i0>=0) || i0>=64 || !(i1>=0) || i1>=64 || !(i2>=0) || i2>=64) return;
    uint32_t cullFront = g_f3dex2 ? 0x0200u : 0x1000u, cullBack = g_f3dex2 ? 0x0400u : 0x2000u;
    uint8_t cull = (uint8_t)(((g_geomMode & cullFront) ? 1 : 0) | ((g_geomMode & cullBack) ? 2 : 0));
    if (cull) g_stats.cullTris++;
    // Mortal Kombat 4 (Midway) deja G_CULL_BOTH puesto al dibujar todo su 2D (menus, retratos, fondos): en su consola
    // esos triangulos se ven, asi que con las dos caras marcadas no se descarta nada (antes solo salia el texto)
    if (cull == 3) cull = 0;
    if (!scratchImage()) { g_screenTris = true; ++g_imageTris; }
    const bool geoZ = (g_geomMode & GEO_ZBUFFER) != 0;
    DrawState st = rdpState();
    st.cull = cull;
    st.noNear = g_noNear;
    // G_ZS_PRIM: la profundidad es la de G_SETPRIMDEPTH y no la de los vertices. Extreme-G XG2 borra asi la Z (un
    // rectangulo de dos triangulos al fondo, sin comparar); con la Z de sus vertices quedaba a media distancia y
    // tapaba la pista y la moto
    const bool primZ = (g_otherL & 4u) != 0 && st.cycle != 2;
    st.depthTest = (geoZ || primZ) && (g_otherL & 0x30u);   // Z_CMP | Z_UPD
    st.depthCmp = (g_otherL & 0x10u) != 0;
    st.depthWrite = (geoZ || primZ) && (g_otherL & 0x20u);
    if (!st.depthTest) st.depthCmp = st.depthWrite = 0;
    st.decal = st.depthTest && ((g_otherL >> 10) & 3u) == ZMODE_DECAL;
    // Con la imagen Z como destino no se pinta nada en pantalla. Mezclando y con prueba de profundidad oscurece la Z (la
    // acerca) donde pasa: es la sombra por volumen de Pilotwings 64 (caras traseras en la Z y luego las delanteras en
    // pantalla, que solo quedan donde el volumen corta el suelo). Se emula con la plantilla; sin esto salia todo el volumen negro
    if (g_depthImg != 0 && g_colorImg == g_depthImg) {
        if (!st.depthCmp || !st.blend || st.blend == 2) return;
        st.zMask = 1; st.depthWrite = 0;
    }
    if (st.depthTest) g_stats.zbTris++;
    GlVertex v[3] = { g_vtxBuf[i0], g_vtxBuf[i1], g_vtxBuf[i2] };
    // El RSP descarta el triangulo con los tres vertices mas alla del plano lejano (los .NoN solo dejan de recortar el
    // cercano). Command & Conquer deja ahi un cuadro negro, y sujetando la Z tapaba el centro de sus videos
    if (st.depthCmp && !primZ && std::all_of(v, v + 3, [](const GlVertex& q) { return q.w > 0.f && q.z > q.w * 1.001f; })) return;
    if (primZ) {
        const float z = std::max(-1.f, std::min(1.f, (float)((g_primDepth >> 16) & 0x7FFFu) / 16383.5f - 1.f));
        for (GlVertex& q : v) q.z = z * q.w;
    }
    // En modo opaco el RDP no repinta un pixel ya cubierto a la misma Z: gana lo dibujado primero. Solo importa en las
    // capas planas (los tres vertices a la misma profundidad): A Bug's Life dibuja en los submenus los iconos, despues la
    // imagen de fondo y por ultimo el negro, todo en el mismo plano
    st.zStrict = st.depthCmp && ((g_otherL >> 10) & 3u) == 0u &&
                 (primZ || (v[0].z * v[1].w == v[1].z * v[0].w && v[0].z * v[2].w == v[2].z * v[0].w));
    // La Z maxima pasa siempre sobre la recien borrada: con la comparacion estricta hay que quedarse justo delante
    if (st.zStrict) for (GlVertex& q : v) if (q.w > 0.f) q.z = std::min(q.z, q.w * (1.f - 1.f / 8192.f));
    // Sin correccion de perspectiva el RDP lee las coordenadas de textura a la mitad (letras de V-Rally 99)
    if (!(g_otherH & OTHERH_TEXTPERSP))
        for (GlVertex& q : v) { q.u *= 0.5f; q.v *= 0.5f; q.u1 *= 0.5f; q.v1 *= 0.5f; }
    if (g_texOn && combinerUsesTexel(g_cc0, g_cc1, st.cycle == 1 ? 2 : 1)) {
        const bool two = st.cycle == 1 && combinerUsesTexel1(g_cc0, g_cc1, 2) && !singleTile(g_texLevel);
        const ScreenLoad* screen0 = screenTile(g_texTile);
        const ScreenLoad* screen1 = two ? screenTile((g_texTile + 1) & 7) : nullptr;
        if (g_texDirty) {
            g_curTex1 = 0;
            if (two && !screen1) { g_curTex1 = resolveTexture((g_texTile + 1) & 7); g_tex1W = g_texW; g_tex1H = g_texH; }
            g_curTex = screen0 ? 0 : resolveTexture(g_texTile); g_texDirty = false;
        }
        st.tex = g_curTex; g_stats.texTris++;
        if (screen1) {
            st.screenTex |= screenBits(screen1, 1);
            const TileDesc& t1 = g_tiles[(g_texTile + 1) & 7];
            const float s1 = shiftScale(t1.shifts), t12 = shiftScale(t1.shiftt), half1 = linearFilter() ? 0.5f : 0.f;
            for (GlVertex& q : v) {
                q.u1 = (screen1->x + q.u1 * s1 - t1.uls / 4.f + half1) / g_screenW;
                q.v1 = 1.f - (screen1->y + q.v1 * t12 - t1.ult / 4.f + half1) / g_screenH;
            }
        } else if (two && g_curTex1) {
            st.tex1 = g_curTex1;
            const TileDesc& t1 = g_tiles[(g_texTile + 1) & 7];
            const float s1 = shiftScale(t1.shifts), t12 = shiftScale(t1.shiftt), half1 = linearFilter() ? 0.5f : 0.f;
            for (GlVertex& q : v) { q.u1 = (q.u1 * s1 - t1.uls / 4.f + half1) / g_tex1W; q.v1 = (q.v1 * t12 - t1.ult / 4.f + half1) / g_tex1H; }
        }
        const TileDesc& t = g_tiles[g_texTile];
        const float ss = shiftScale(t.shifts), st2 = shiftScale(t.shiftt);
        const float half = linearFilter() ? 0.5f : 0.f;     // centro del texel en filtrado bilineal
        if (!screen0 && !two && linearFilter() && v[0].w > 0.f && v[0].w == v[1].w && v[0].w == v[2].w) {
            float px[3], py[3], tu[3], tv[3];
            for (int i = 0; i < 3; ++i) {
                px[i] = (v[i].x / v[i].w + 1.f) * g_screenW * 0.5f; py[i] = (1.f - v[i].y / v[i].w) * g_screenH * 0.5f;
                tu[i] = v[i].u * ss - t.uls / 4.f; tv[i] = v[i].v * st2 - t.ult / 4.f;
            }
            const int usedW = t.masks ? 0 : flatReach(px, tu, (t.lrs - t.uls) / 4 + 1);
            const int usedH = t.maskt ? 0 : flatReach(py, tv, (t.lrt - t.ult) / 4 + 1);
            if (usedW || usedH) { st.tex = resolveTexture(g_texTile, false, nullptr, usedW, usedH); g_texDirty = true; }
        }
        for (GlVertex& q : v) {  // texeles -> [0,1]
            q.u = (q.u * ss - t.uls / 4.f + half) / g_texW;
            q.v = (q.v * st2 - t.ult / 4.f + half) / g_texH;
            if (screen0) {
                q.u = (screen0->x + q.u * g_texW) / g_screenW;
                q.v = 1.f - (screen0->y + q.v * g_texH) / g_screenH;
            }
        }
        st.screenTex |= screenBits(screen0, 0);
    }
    if (scratchImage()) rasterScratch(st, v);
    else appendVerts(f, st, v, 3, clipToViewport(g_scissor));
}

// Dos triangulos que cubren [x0,x1] x [y0,y1] en pixeles de la N64
template <class Vertex>
static void pushRect(FrameBuild& f, const DrawState& st, float x0, float y0, float x1, float y1, Vertex&& vertex) {
    const GlVertex q00 = vertex(x0, y0), q10 = vertex(x1, y0), q01 = vertex(x0, y1), q11 = vertex(x1, y1);
    const GlVertex quad[6] = { q00, q10, q01, q10, q11, q01 };
    appendVerts(f, st, quad, 6, g_scissor);
}

static GlVertex screenVertex(float x, float y, float r, float g, float b, float u, float v) {
    return { x / (g_screenW * 0.5f) - 1.f, 1.f - y / (g_screenH * 0.5f), 0.f, 1.f, r, g, b, 1.f, u, v, u, v };
}
// Los rectangulos del RDP no llevan sombreado: en 1 y 2 ciclos SHADE vale 0 (color y alfa). Con 1, un rectangulo
// translucido con G_CC_SHADE salia como un bloque blanco que tapaba los rotulos (Wave Race 64, Duke Nukem 64, Quake 64)
static void noShade(GlVertex& q) { q.r = q.g = q.b = q.a = 0.f; }

// Borrado de la Z despues de haber dibujado con ella: el glClear del principio no basta. A Bug's Life pinta el fondo lejano
// con un plano cercano de 200 unidades, borra la Z y dibuja encima el escenario y los personajes con otra proyeccion; sin
// este borrado el fondo quedaba delante (laminas flotando y personajes sin cabeza)
static void pushDepthClear(FrameBuild& f, float x0, float y0, float x1, float y1) {
    bool written = false;
    for (size_t i = f.batches.size(); i > 0 && !written && !f.batches[i - 1].st.zClear; --i)
        written = f.batches[i - 1].st.depthWrite || f.batches[i - 1].st.zMask;
    if (!written) return;  // nada que borrar: basta con el glClear del cuadro
    DrawState st{};
    st.cc0 = CC_SHADE0; st.cc1 = CC_SHADE1; st.cycle = 2; st.depthTest = st.depthWrite = st.zClear = 1; st.scissor = g_scissor;
    auto vertex = [](float x, float y) {
        GlVertex q = screenVertex(x, y, 0.f, 0.f, 0.f, 0.f, 0.f);
        q.z = q.w;  // el plano lejano
        return q;
    };
    const GlVertex quad[6] = { vertex(x0, y0), vertex(x1, y0), vertex(x0, y1), vertex(x1, y0), vertex(x1, y1), vertex(x0, y1) };
    // Sin appendVerts: no cuenta como dibujo en la imagen
    f.batches.push_back({ (GLint)f.verts.size(), 6, st });
    f.verts.insert(f.verts.end(), quad, quad + 6);
}

// ---- Imagenes fuera de pantalla ---------------------------------------------------------------
// El juego compone imagenes con rectangulos en un framebuffer que no es la pantalla y luego las usa como textura (los
// menus de Pokemon Stadium: textos e iconos sobre un fondo). La GPU solo dibuja la pantalla, asi que esos pixeles se
// escriben ademas en la RDRAM: solo 16 bits, rectangulos con textura y el relleno que los precede
static struct { uint32_t image, word; int x0, y0, x1, y1; bool pending; } g_offFill{};

// ---- Imagenes dibujadas por la GPU y releidas como textura -------------------------------------
// El juego dibuja una vez un decorado en una imagen del ancho de la pantalla y despues la copia 1:1 debajo de cada cuadro
// (Triple Play 2000: el estadio visto desde el bate, en una imagen que el VI nunca muestra). La GPU no lo deja en la RDRAM,
// que conserva lo que hubiera antes (rayas de basura o negro): se guardan sus triangulos y se repiten en lugar de la copia.
// Mario Golf hace lo mismo con un framebuffer: pinta el campo, lo copia a otra imagen y lo repone desde alli
struct RenderedImage {
    uint32_t image = 0, width = 0, rows = 0, task = 0, used = 0, restored = 0, into = 0;
    uint64_t hash = 0;  // la RDRAM de la imagen al dibujarla: si cambia, la CPU ha puesto ahi otra cosa y manda la memoria
    bool framebuffer = false;  // un framebuffer o su copia: mostrarlo no lo invalida, volver a dibujar en el si
    bool covered = false;
    bool unhashed = false;     // copia recien anotada: la suma se toma cuando terminan sus franjas
    size_t replay = 0;         // primer lote de la tarea en curso con sus triangulos repuestos (+1; 0 = ninguno)
    Scissor copied{};          // lo que abarcan las baldosas copiadas hasta ahora
    FrameBuild build;
    std::vector<std::pair<int, uint32_t>> textures;  // ranura y version de las que usa
};
static RenderedImage g_rendered[6];
static size_t g_imageFrom = 0;  // primer vertice dibujado en la imagen de color actual
static bool g_fbCopies = false;   // el juego copia framebuffers enteros con el RDP: se guarda lo dibujado en ellos

static bool renderTarget(uint32_t image) {  // el VI no ha leido de ella hace poco
    for (const auto& origin : g_shownOrigins) { const uint32_t at = origin.load(); if (at >= image && at - image < 0x1000u) return false; }
    return true;
}

static uint64_t hashRdram(const uint8_t* r, uint32_t at, uint32_t bytes) {
    uint64_t h = 1469598103934665603ull;
    for (uint32_t i = 0; i + 8u <= bytes; i += 8u) { uint64_t word; std::memcpy(&word, r + at + i, 8); h = (h ^ word) * 1099511628211ull; }
    return h;
}

static RenderedImage* renderedSlot(uint32_t image) {  // la suya, o la que lleva mas tiempo sin usarse
    RenderedImage* slot = &g_rendered[0];
    for (RenderedImage& kept : g_rendered) if (kept.used < slot->used) slot = &kept;
    for (RenderedImage& kept : g_rendered) if (kept.image == image) slot = &kept;
    return slot;
}

// La ultima linea no cuenta en un framebuffer: Conker escribe por su cuenta dos pixeles al final de su copia de la pausa
static uint64_t imageHash(const uint8_t* r, const RenderedImage& kept) {
    return hashRdram(r, kept.image, kept.width * (kept.rows - (kept.framebuffer ? 1u : 0u)) * 2u);
}

// Al dejar una imagen de color: guarda lo dibujado en ella
static void keepRenderedImage(const FrameBuild& f, const uint8_t* r) {
    for (RenderedImage& kept : g_rendered)
        if (kept.unhashed) { kept.hash = imageHash(r, kept); kept.unhashed = false; }
    for (GpuImage& kept : g_screenCopies)
        if (kept.unhashed) { kept.hash = gpuImageHash(r, kept); kept.unhashed = false; }
    const uint32_t image = g_colorImg, width = g_colorWidth, rows = (uint32_t)std::max(0, std::min(g_scissorPx.y1, 480));
    if (f.verts.size() <= g_imageFrom) return;  // no se ha dibujado nada
    for (RenderedImage& kept : g_rendered)  // otra tarea dibuja en ella: lo guardado ya no es lo que contiene
        if (kept.image == image && kept.framebuffer && kept.task != g_parseFrame) kept = {};
    if (f.verts.size() <= g_imageFrom + 6u || !g_color16 || !image || image == g_depthImg || image == g_lastDepthImg
        || width < 256u || width != g_screenWidth.load() || !rows || image + (uint64_t)width * rows * 2u > 0x00800000u) return;
    // Un framebuffer solo si lleva 3D o un borrado entero (y la CPU no lo refleja ya en la RDRAM), y siempre: el juego puede
    // copiarlo una unica vez, despues de dibujarlo (la pausa de Conker). El limite corta una composicion que crece sobre si misma
    const bool shown = !renderTarget(image);
    if (shown && g_imageTris < 64u && !(g_imageCovered && !g_mirrorScreen)) return;
    if ((shown || g_fbCopies) && f.verts.size() - g_imageFrom > 60000u) return;
    RenderedImage* slot = renderedSlot(image);
    if (slot->image != image || slot->task != g_parseFrame) { slot->build = {}; slot->textures.clear(); slot->rows = 0; }
    slot->image = image; slot->width = width; slot->rows = std::max(slot->rows, rows); slot->task = slot->used = g_parseFrame;
    slot->restored = 0; slot->framebuffer = shown || g_fbCopies; slot->covered = g_imageCovered;
    slot->hash = imageHash(r, *slot);
    for (const DrawBatch& b : f.batches) {
        const size_t first = std::max((size_t)b.first, g_imageFrom), end = (size_t)b.first + (size_t)b.count;
        if (end <= first || b.st.zClear) continue;
        slot->build.batches.push_back({ (GLint)slot->build.verts.size(), (GLsizei)(end - first), b.st });
        slot->build.verts.insert(slot->build.verts.end(), f.verts.begin() + first, f.verts.begin() + end);
        for (int tex : { b.st.tex, b.st.tex1 }) if (tex) slot->textures.push_back({ tex, g_textures[tex - 1].version });
    }
    std::sort(slot->textures.begin(), slot->textures.end());
    slot->textures.erase(std::unique(slot->textures.begin(), slot->textures.end()), slot->textures.end());
}

// Que la cache no descarte las texturas de lo guardado. Si el VI ha llegado a mostrar una imagen aparte era un framebuffer: fuera
static void touchRenderedTextures() {
    for (RenderedImage& kept : g_rendered) {
        if (kept.image && !kept.framebuffer && !renderTarget(kept.image)) kept = {};
        for (const auto& tex : kept.textures) if (g_textures[tex.first - 1].version == tex.second) g_textures[tex.first - 1].lastFrame = g_parseFrame;
    }
}

// Un rectangulo que copia 1:1 un trozo de una imagen guardada al mismo sitio: en su lugar se pintan sus triangulos (una vez
// por tarea) y la copia se salta. Si el destino es una imagen que no se muestra, solo se anota que ahora contiene lo mismo
static void clipReplay(FrameBuild& f, const RenderedImage& kept) {
    for (size_t i = 0; i < kept.build.batches.size() && kept.replay - 1u + i < f.batches.size(); ++i) {
        const Scissor& own = kept.build.batches[i].st.scissor;
        f.batches[kept.replay - 1u + i].st.scissor = { std::max(own.x0, kept.copied.x0), std::max(own.y0, kept.copied.y0),
                                                       std::min(own.x1, kept.copied.x1), std::min(own.y1, kept.copied.y1) };
    }
}

// Repone `kept` en la imagen de color actual, dentro del rectangulo dado en pixeles
static bool replayRenderedImage(FrameBuild& f, RenderedImage& kept, float x0, float y0, float x1, float y1) {
    auto fraction = [](float pixel, float size) { return (uint16_t)std::lround(std::max(0.f, std::min(1.f, pixel / size)) * 65535.f); };
    const Scissor rect = { std::max(g_scissor.x0, fraction(x0, g_screenW)), std::max(g_scissor.y0, fraction(y0, g_screenH)),
                           std::min(g_scissor.x1, fraction(x1, g_screenW)), std::min(g_scissor.y1, fraction(y1, g_screenH)) };
    if (kept.restored == g_parseFrame && kept.into == g_colorImg) {
        if (kept.replay) {
            kept.copied = { std::min(kept.copied.x0, rect.x0), std::min(kept.copied.y0, rect.y0),
                            std::max(kept.copied.x1, rect.x1), std::max(kept.copied.y1, rect.y1) };
            clipReplay(f, kept);
        }
        return true;
    }
    bool valid = (kept.framebuffer || renderTarget(kept.image))
        && imageHash(g_taskRdram, kept) == kept.hash;
    for (const auto& tex : kept.textures) valid = valid && g_textures[tex.first - 1].version == tex.second;
    if (!valid) { kept = {}; return false; }
    kept.restored = kept.used = g_parseFrame; kept.into = g_colorImg; kept.replay = 0;
    if (kept.framebuffer && renderTarget(g_colorImg)) {
        RenderedImage* to = renderedSlot(g_colorImg);
        if (to == &kept) return false;
        *to = kept;
        to->image = g_colorImg; to->task = g_parseFrame; to->restored = to->into = 0; to->unhashed = true; to->replay = 0;
        return true;
    }
    for (DrawBatch b : kept.build.batches) { b.first += (GLint)f.verts.size(); f.batches.push_back(b); }
    f.verts.insert(f.verts.end(), kept.build.verts.begin(), kept.build.verts.end());
    g_imageTris += (uint32_t)(kept.build.verts.size() / 3u);
    g_imageCovered = g_imageCovered || kept.covered;
    if (kept.framebuffer) {
        kept.replay = f.batches.size() - kept.build.batches.size() + 1u; kept.copied = rect;
        clipReplay(f, kept);
    }
    g_drawImage = g_paintImage = g_colorImg;
    return true;
}

// Con mezcla contra la memoria (P o M del mezclador = CLR_MEM) no es una copia: ahi la imagen no sustituye a la pantalla.
// Salvo que sea la translucida de siempre (entrada x A_IN + memoria x (1 - A_IN)) en un ciclo con un alfa fijo de 1: Waialae
// repone asi el campo guardado en la pantalla de golpeo (alfa de la primitiva a 255) y salia negro, con ruido arriba
static bool blendsWithMemory() {
    const uint32_t mux = g_otherL >> (cycleType() == 1u ? 0u : 2u);
    if (!(g_otherL & 0x4000u) || cycleType() >= 2u || (((mux >> 28) & 3u) != 1u && ((mux >> 20) & 3u) != 1u)) return false;
    // Alfa del combinador (A - B) x C + D: es D si C vale cero (7)
    const uint32_t c = (g_cc1 >> 18) & 7u, d = g_cc1 & 7u;
    const bool opaque = c == 7u && (d == 6u || (d == 3u && (g_primColor & 0xFFu) == 0xFFu) || (d == 5u && (g_envColor & 0xFFu) == 0xFFu));
    return !(opaque && cycleType() == 0u && (g_otherL & 0x2000u) == 0u && (g_otherL >> 16) == 0x0050u);
}

// Ancho de la imagen de la que se cargo: con G_LOADBLOCK se declara de 1 texel y la linea la da la tesela que se pinta.
// Cruis'n USA guarda asi la carrera en la memoria del Z al pausar y la repone en cada cuadro: el fondo salia negro
static uint32_t lineWidth(uint32_t width, const TileDesc& t) { return width == 1u && t.siz == 2u ? t.line * 4u : width; }

static bool restoreRenderedImage(FrameBuild& f, int tile, float x0, float y0, float x1, float y1, float s0, float t0) {
    const TileDesc& t = g_tiles[tile];
    const TmemSource& source = g_tmemSource[t.tmem & 511u];
    const uint32_t width = lineWidth(source.width, t);
    if (t.fmt != 0 || t.siz != 2 || source.siz != 2 || g_colorWidth != width || blendsWithMemory()) return false;
    const bool whole = width == g_screenWidth.load() && x1 - x0 >= (float)width - 16.f;  // franjas de la pantalla
    if (whole && g_colorImg != g_timgAddr && !renderTarget(g_timgAddr)) g_fbCopies = true;
    // Los trozos sueltos de la pantalla copiada (barridos) no se reponen: juntos solo se sabria recortar a la caja que los
    // encierra. Salen de la superficie guardada
    if (!whole)
        for (const GpuImage& copy : g_screenCopies)
            if (copy.image && !copy.background && source.addr >= copy.image && source.addr - copy.image < width * copy.rows * 2u) return false;
    const int64_t from = (int64_t)source.addr + ((int64_t)(t0 - t.ult / 4.f) * width + (int64_t)(s0 - t.uls / 4.f)) * 2;
    for (RenderedImage& kept : g_rendered) {
        if (!kept.image || kept.width != width || g_colorImg == kept.image || y0 >= (float)kept.rows
            || from != (int64_t)kept.image + ((int64_t)y0 * kept.width + (int64_t)x0) * 2) continue;
        return replayRenderedImage(f, kept, x0, y0, x1, y1);
    }
    return false;
}

// Lo mismo con un fondo de S2DEX que copia 1:1 la pantalla entera. Majora's Mask guarda asi el framebuffer en la memoria
// del Z al pausar y lo repone en cada cuadro de la pausa; la GPU no deja esos pixeles en la RDRAM y el fondo salia negro
static bool restoreBackgroundImage(FrameBuild& f, uint32_t image, uint32_t width, float frameW, float frameH) {
    if (width != g_screenWidth.load() || g_colorWidth != width || image == g_colorImg || frameW < (float)width - 16.f) return false;
    for (RenderedImage& kept : g_rendered) {
        if (kept.image != image || kept.width != width || frameH > (float)kept.rows + 8.f) continue;
        return replayRenderedImage(f, kept, 0.f, 0.f, frameW, frameH);
    }
    return false;
}

// Imagen que el VI nunca ha mostrado y donde el juego compone algo que despues copia a la pantalla; se escribe solo en la RDRAM.
// Vigilante 8 compone "PRESS START" en un bufer de 320 con pantalla de 640. Gauntlet Legends compone su marcador en una tira
// del ancho de la pantalla (416x50) cada vez que cambia: tratada como pantalla, la copia leia ceros y no habia marcador
static bool sideBuffer() {
    if (!g_color16 || !g_colorImg || g_colorImg == g_depthImg || g_colorImg == g_lastDepthImg) return false;
    const uint32_t screen = g_screenWidth.load();
    const bool half = g_colorWidth == 320u && screen == 640u;
    const bool strip = g_colorWidth == screen && g_scissorPx.y1 > 0 && (uint32_t)g_scissorPx.y1 * 4u <= screen && g_imageTris == 0;
    return (half || strip) && !shownImage(g_colorImg);
}
static bool offscreenImage() {
    if (sideBuffer()) return true;
    const uint32_t screen = g_screenWidth.load();
    return g_color16 && g_colorImg && g_colorImg != g_depthImg && g_colorImg != g_lastDepthImg && g_colorWidth
        && g_colorWidth != screen && g_colorWidth * 2u != screen && g_colorWidth != 320u && g_colorWidth != 640u;
}

// Copia de una region de un framebuffer visible a una imagen que nunca se muestra: es para releerla, no para verla
static bool screenReadback(int tile) {
    if (!g_color16 || !g_colorImg || shownImage(g_colorImg)) return false;  // puede ser la memoria del Z (pausa de Conker)
    if (g_timgSiz != 2u || !g_timgAddr) return false;
    const uint32_t screen = g_screenWidth.load();
    // Cargada con G_LOADBLOCK (ver lineWidth): cada franja empieza mas abajo dentro del framebuffer
    if (g_timgWidth == 1u) {
        if (lineWidth(g_timgWidth, g_tiles[tile & 7]) != screen) return false;
        const uint32_t bytes = screen * (uint32_t)g_screenH * 2u;
        for (const auto& origin : g_shownOrigins) {
            const uint32_t at = origin.load();
            if (at && g_timgAddr + 0x1000u > at && g_timgAddr < at + bytes) return true;
        }
        return false;
    }
    return (g_timgWidth == screen || g_timgWidth == 320u || g_timgWidth == 640u) && shownImage(g_timgAddr);
}
// Color de mezcla x cobertura de la memoria (entrada x 0 + CLR_BL x A_MEM, un ciclo): el juego vuelca en el framebuffer la
// cobertura de cada pixel para suavizar despues los bordes (PreRender de los Zelda al pausar). La GPU no la tiene: es como
// si todo estuviera cubierto. Sin escribirlo, la CPU filtraba toda la imagen guardada y el fondo de la pausa salia negro
static bool coverageFetch() {
    return cycleType() == 0u && (g_otherL & 0x4000u) && ((g_otherL >> 26) & 3u) == 3u && ((g_otherL >> 22) & 3u) == 2u && ((g_otherL >> 18) & 3u) == 1u;
}
static void fillFullCoverage(const uint8_t* r, float x0, float y0, float x1, float y1) {
    if (!g_color16 || !g_colorImg || !g_colorWidth) return;
    uint8_t* ram = const_cast<uint8_t*>(r);
    const int right = std::min({ (int)x1, (int)g_colorWidth, g_scissorPx.x1 }), bottom = std::min({ (int)y1, 480, g_scissorPx.y1 });
    for (int y = std::max((int)y0, g_scissorPx.y0); y < bottom; ++y)
        for (int x = std::max((int)x0, g_scissorPx.x0); x < right; ++x) {
            const uint64_t at = g_colorImg + ((uint64_t)y * g_colorWidth + (uint32_t)x) * 2u;
            if (at + 2u <= 0x00800000u) *reinterpret_cast<uint16_t*>(ram + ((uint32_t)at ^ 2u)) = 0xFFFFu;
        }
}
static bool mirrorScreen() {
    return g_mirrorScreen && !g_screenTris && g_color16 && g_colorImg && g_colorImg != g_depthImg && g_colorImg != g_lastDepthImg;
}

static void writePixel16(uint8_t* ram, uint32_t x, uint32_t y, uint16_t value) {
    const uint64_t at = g_colorImg + ((uint64_t)y * g_colorWidth + x) * 2u;
    if (at + 2u <= 0x00800000u) *reinterpret_cast<uint16_t*>(ram + ((uint32_t)at ^ 2u)) = value;
}

// Un pixel del RDP escrito en la RDRAM: los dos ciclos del combinador, las pruebas de alfa y la mezcla. Los triangulos
// traen ademas su sombreado, el segundo texel y la niebla. Devuelve false si el pixel se descarta
static bool writeCombined(uint8_t* ram, uint32_t x, uint32_t y, const float tex[4], const float* shade = nullptr,
                          const float* tex1 = nullptr, const DrawState* fog = nullptr) {
    const uint32_t cyc = cycleType();
    const float prim[4] = { (g_primColor >> 24) / 255.f, ((g_primColor >> 16) & 255u) / 255.f, ((g_primColor >> 8) & 255u) / 255.f, (g_primColor & 255u) / 255.f };
    const float env[4] = { (g_envColor >> 24) / 255.f, ((g_envColor >> 16) & 255u) / 255.f, ((g_envColor >> 8) & 255u) / 255.f, (g_envColor & 255u) / 255.f };
    const float lod = g_primLod / 255.f;
    const float keyScale[3] = { (g_keyScale >> 24) / 255.f, ((g_keyScale >> 16) & 255u) / 255.f, ((g_keyScale >> 8) & 255u) / 255.f };
    const float keyCenter[3] = { (g_keyCenter >> 24) / 255.f, ((g_keyCenter >> 16) & 255u) / 255.f, ((g_keyCenter >> 8) & 255u) / 255.f };
    // Los dos ciclos del combinador: (A - B) * C + D de color y de alfa
    const uint32_t cc[2][4] = { { (g_cc0 >> 20) & 15u, (g_cc1 >> 28) & 15u, (g_cc0 >> 15) & 31u, (g_cc1 >> 15) & 7u },
                                { (g_cc0 >> 5) & 15u, (g_cc1 >> 24) & 15u, g_cc0 & 31u, (g_cc1 >> 6) & 7u } };
    const uint32_t ac[2][4] = { { (g_cc0 >> 12) & 7u, (g_cc1 >> 12) & 7u, (g_cc0 >> 9) & 7u, (g_cc1 >> 9) & 7u },
                                { (g_cc1 >> 21) & 7u, (g_cc1 >> 3) & 7u, (g_cc1 >> 18) & 7u, g_cc1 & 7u } };
    float out[4] = { tex[0], tex[1], tex[2], tex[3] };
    const float white[4] = { 1.f, 1.f, 1.f, 1.f };
    if (!shade) shade = white;
    if (!tex1) tex1 = tex;
    if (cyc != 2u) {
        float comb[4] = { 0.f, 0.f, 0.f, 0.f };
        for (uint32_t pass = 0; pass <= (cyc == 1u ? 1u : 0u); ++pass) {
            const float* t0 = pass ? tex1 : tex;  // en el 2o ciclo los texeles van cambiados
            const float* t1 = pass ? tex : tex1;
            auto color = [&](uint32_t i, int ch) {
                switch (i) { case 0: return comb[ch]; case 1: return t0[ch]; case 2: return t1[ch]; case 3: return prim[ch]; case 4: return shade[ch]; case 5: return env[ch]; default: return 0.f; }
            };
            auto alpha = [&](uint32_t i) {
                switch (i) { case 0: return comb[3]; case 1: return t0[3]; case 2: return t1[3]; case 3: return prim[3]; case 4: return shade[3]; case 5: return env[3]; case 6: return 1.f; default: return 0.f; }
            };
            auto factor = [&](uint32_t i, int ch) {
                if (i < 6u) return color(i, ch);
                switch (i) { case 6: return keyScale[ch]; case 7: return comb[3]; case 8: return t0[3]; case 9: return t1[3]; case 10: return prim[3]; case 11: return shade[3]; case 12: return env[3]; case 14: return lod; case 15: return convertK5(g_convert); default: return 0.f; }
            };
            float next[4];
            for (int ch = 0; ch < 3; ++ch) {
                const float a = cc[pass][0] == 6u ? 1.f : color(cc[pass][0], ch);
                const float b = cc[pass][1] == 6u ? keyCenter[ch] : (cc[pass][1] == 7u ? convertK4(g_convert) : color(cc[pass][1], ch));
                const float d = cc[pass][3] == 6u ? 1.f : color(cc[pass][3], ch);
                next[ch] = std::min(1.f, std::max(0.f, (a - b) * factor(cc[pass][2], ch) + d));
            }
            const float m = ac[pass][2] == 0u ? 0.f : (ac[pass][2] == 6u ? lod : alpha(ac[pass][2]));
            next[3] = std::min(1.f, std::max(0.f, (alpha(ac[pass][0]) - alpha(ac[pass][1])) * m + alpha(ac[pass][3])));
            std::copy(next, next + 4, comb);
        }
        std::copy(comb, comb + 4, out);
        if ((g_otherL & 0x1000u) && out[3] < 0.5f) return false;                    // CVG_X_ALPHA
        if ((g_otherL & 3u) == 1u && out[3] * 255.f < (float)(g_blendColor & 255u)) return false;
        if (fog && (fog->fog == 1 || fog->fog == 2))
            for (int ch = 0; ch < 3; ++ch)
                out[ch] += (((fog->fogColor >> (24 - 8 * ch)) & 255u) / 255.f - out[ch]) * (fog->fog == 1 ? shade[3] : (fog->fogColor & 255u) / 255.f);
        if (fog && (fog->fog == 5 || fog->fog == 6)) {
            for (int ch = 0; ch < 3; ++ch) out[ch] = ((fog->fogColor >> (24 - 8 * ch)) & 255u) / 255.f;
            out[3] = fog->fog == 6 ? shade[3] : (fog->fogColor & 255u) / 255.f;
        }
        if (g_otherL & 0x4000u) {                                                      // FORCE_BL: mezcla por alfa
            const uint64_t at = g_colorImg + ((uint64_t)y * g_colorWidth + x) * 2u;
            if (at + 2u > 0x00800000u) return false;
            const uint32_t old = from5551(*reinterpret_cast<const uint16_t*>(ram + ((uint32_t)at ^ 2u)));
            const int add = addBlendFactor();
            const float a = add == 1 ? (g_fogColor & 255u) / 255.f : add == 2 ? shade[3] : out[3];
            float in = a, memory = add >= 0 ? 1.f : 1.f - a;
            if (const int first = memoryFirstBlend()) { in = first == 4 ? 1.f - a : 1.f; memory = a; }
            for (int ch = 0; ch < 3; ++ch) out[ch] = std::min(1.f, out[ch] * in + ((old >> (8 * ch)) & 255u) / 255.f * memory);
        }
        out[3] = 1.f;
    } else if ((g_otherL & 3u) == 1u && out[3] < 0.5f) return false;
    writePixel16(ram, (uint32_t)x, (uint32_t)y, (uint16_t)(((uint32_t)(out[0] * 31.f + 0.5f) << 11) | ((uint32_t)(out[1] * 31.f + 0.5f) << 6)
                                                       | ((uint32_t)(out[2] * 31.f + 0.5f) << 1) | (out[3] >= 0.5f ? 1u : 0u)));
    return true;
}

// El relleno que precede a lo que se compone en la imagen: se escribe con lo primero que se dibuja encima
static void flushOffFill(uint8_t* ram) {
    if (!g_offFill.pending || g_offFill.image != g_colorImg) return;
    for (int y = g_offFill.y0; y <= g_offFill.y1; ++y)
        for (int x = g_offFill.x0; x <= g_offFill.x1 && x < (int)g_colorWidth; ++x)
            writePixel16(ram, (uint32_t)x, (uint32_t)y, (uint16_t)((x & 1) ? g_offFill.word : g_offFill.word >> 16));
    g_offFill.pending = false;
}

// Muestra de una textura de la cache, con su envoltura y su filtro, como la haria la GPU
static void sampleTexture(int slot, float u, float v, float out[4]) {
    if (!slot) { out[0] = out[1] = out[2] = out[3] = 1.f; return; }
    const TexImage& im = g_textures[slot - 1];
    auto wrapAt = [](int c, int n, uint8_t mode) {
        if (mode == 2) return std::min(std::max(c, 0), n - 1);
        if (mode == 1) { const int m = ((c % (2 * n)) + 2 * n) % (2 * n); return m < n ? m : 2 * n - 1 - m; }
        return ((c % n) + n) % n;
    };
    const float x = std::max(-65536.f, std::min(65536.f, u * im.w - (im.linear ? 0.5f : 0.f)));
    const float y = std::max(-65536.f, std::min(65536.f, v * im.h - (im.linear ? 0.5f : 0.f)));
    const int x0 = (int)std::floor(x), y0 = (int)std::floor(y);
    const float fx = im.linear ? x - x0 : 0.f, fy = im.linear ? y - y0 : 0.f;
    const float weight[4] = { (1.f - fx) * (1.f - fy), fx * (1.f - fy), (1.f - fx) * fy, fx * fy };
    out[0] = out[1] = out[2] = out[3] = 0.f;
    for (int k = 0; k < 4; ++k) {
        if (weight[k] == 0.f) continue;
        const uint32_t texel = im.rgba[(size_t)wrapAt(y0 + (k >> 1), im.h, im.wrapT) * im.w + wrapAt(x0 + (k & 1), im.w, im.wrapS)];
        for (int ch = 0; ch < 4; ++ch) out[ch] += ((texel >> (8 * ch)) & 255u) / 255.f * weight[k];
    }
}

// Un triangulo en una imagen diminuta que el juego usara despues como textura (Pokemon Stadium dibuja asi, una sola vez,
// la cabeza del entrenador del marcador): la GPU no lo deja en la RDRAM, de donde se lee. La profundidad va aparte
static void rasterScratch(const DrawState& st, const GlVertex* v) {
    if (!g_color16 || !g_taskRdram || g_colorImg == g_depthImg || g_colorImg == g_lastDepthImg || cycleType() == 3u) return;
    uint8_t* ram = const_cast<uint8_t*>(g_taskRdram);
    static std::vector<float> s_depth;
    const int width = (int)g_colorWidth, maxRows = 256;
    // El RSP recorta al volumen de vision ensanchado por la razon de recorte (como clipToViewport en la GPU), ademas de la
    // tijera del RDP. Knockout Kings 2000 dibuja cada retrato en un bufer de 73x66 con la tijera de la pantalla entera y razon 1:
    // sin esto el torso seguia mas abajo y pisaba el monticulo del juego (ya no podia reservar memoria y se colgaba)
    const Scissor view = clipToViewport(SCISSOR_FULL);
    auto pixel = [](uint16_t fraction, float size) { return (int)std::lround(fraction * size / 65535.f); };
    if (g_scratchClearDepth) { g_scratchClearDepth = false; s_depth.assign((size_t)width * maxRows, 2.f); }
    if (s_depth.size() < (size_t)width * maxRows) return;
    // Recorte contra el plano cercano (w > 0)
    GlVertex poly[4];
    int count = 0;
    for (int i = 0; i < 3; ++i) {
        const GlVertex& a = v[i];
        const GlVertex& b = v[(i + 1) % 3];
        const float da = a.w - 0.001f, db = b.w - 0.001f;
        if (da >= 0.f) poly[count++] = a;
        if ((da >= 0.f) != (db >= 0.f)) {
            const float k = da / (da - db);
            GlVertex m = a;
            float* out = &m.x;
            for (size_t n = 0; n < sizeof(GlVertex) / sizeof(float); ++n) out[n] = (&a.x)[n] + ((&b.x)[n] - (&a.x)[n]) * k;
            poly[count++] = m;
        }
    }
    for (int tri = 1; tri + 1 < count; ++tri) {
        const GlVertex* p[3] = { &poly[0], &poly[tri], &poly[tri + 1] };
        float sx[3], sy[3], iw[3];
        for (int i = 0; i < 3; ++i) {
            iw[i] = 1.f / p[i]->w;
            sx[i] = (p[i]->x * iw[i] + 1.f) * g_screenW * 0.5f;
            sy[i] = (1.f - p[i]->y * iw[i]) * g_screenH * 0.5f;
        }
        const float area = (sx[1] - sx[0]) * (sy[2] - sy[0]) - (sx[2] - sx[0]) * (sy[1] - sy[0]);
        if (std::fabs(area) < 1e-6f || (st.cull == 1 && area < 0.f) || (st.cull == 2 && area > 0.f)) continue;  // cara delantera: antihoraria
        const float lowX = std::min({ sx[0], sx[1], sx[2] }), highX = std::max({ sx[0], sx[1], sx[2] });
        const float lowY = std::min({ sy[0], sy[1], sy[2] }), highY = std::max({ sy[0], sy[1], sy[2] });
        const int left = std::max({ (int)std::floor(std::max(lowX, 0.f)), g_scissorPx.x0, pixel(view.x0, g_screenW) });
        const int right = std::min({ (int)std::ceil(std::min(highX, 4096.f)), width, g_scissorPx.x1, pixel(view.x1, g_screenW) });
        const int top = std::max({ (int)std::floor(std::max(lowY, 0.f)), g_scissorPx.y0, pixel(view.y0, g_screenH) });
        const int bottom = std::min({ (int)std::ceil(std::min(highY, 4096.f)), maxRows, g_scissorPx.y1, pixel(view.y1, g_screenH) });
        if (left >= right || top >= bottom) continue;
        flushOffFill(ram);
        for (int y = top; y < bottom; ++y)
            for (int x = left; x < right; ++x) {
                const float px = x + 0.5f, py = y + 0.5f;
                float b[3];
                b[0] = ((sx[2] - sx[1]) * (py - sy[1]) - (sy[2] - sy[1]) * (px - sx[1])) / area;
                b[1] = ((sx[0] - sx[2]) * (py - sy[2]) - (sy[0] - sy[2]) * (px - sx[2])) / area;
                b[2] = 1.f - b[0] - b[1];
                if (b[0] < -1e-5f || b[1] < -1e-5f || b[2] < -1e-5f) continue;
                const float z = b[0] * p[0]->z * iw[0] + b[1] * p[1]->z * iw[1] + b[2] * p[2]->z * iw[2];
                float& depth = s_depth[(size_t)y * width + x];
                if (st.depthCmp && z > depth + (st.decal ? 0.002f : 0.f)) continue;
                const float q[3] = { b[0] * iw[0], b[1] * iw[1], b[2] * iw[2] };
                const float norm = 1.f / (q[0] + q[1] + q[2]);
                auto at = [&](float GlVertex::*m) { return (q[0] * (p[0]->*m) + q[1] * (p[1]->*m) + q[2] * (p[2]->*m)) * norm; };
                const float shade[4] = { at(&GlVertex::r), at(&GlVertex::g), at(&GlVertex::b), at(&GlVertex::a) };
                float tex[4], tex1[4];
                sampleTexture(st.tex, at(&GlVertex::u), at(&GlVertex::v), tex);
                if (st.tex1) sampleTexture(st.tex1, at(&GlVertex::u1), at(&GlVertex::v1), tex1);
                if (writeCombined(ram, (uint32_t)x, (uint32_t)y, tex, shade, st.tex1 ? tex1 : nullptr, &st) && st.depthWrite) depth = z;
            }
    }
}

static void offscreenTexRect(const uint8_t* r, uint32_t w0, uint32_t w1, uint32_t st0, uint32_t step, bool flip) {
    uint8_t* ram = const_cast<uint8_t*>(r);
    const uint32_t cyc = cycleType();
    if (cyc == 3u) return;
    float x1 = ((w0 >> 12) & 0xFFFu) / 4.f, y1 = (w0 & 0xFFFu) / 4.f;
    const float x0 = ((w1 >> 12) & 0xFFFu) / 4.f, y0 = (w1 & 0xFFFu) / 4.f;
    if (cyc == 2u) { x1 += 1.f; y1 += 1.f; }
    if (!(x1 > x0) || !(y1 > y0)) return;
    // El recorte del RDP vale tambien aqui. En copia el borde inferior es inclusivo y sin recortarlo se escribia una linea
    // de mas tras la imagen (Mario Tennis: borraba la cabecera del bloque siguiente de su monticulo y el juego se colgaba)
    const int left = std::max((int)x0, g_scissorPx.x0), right = std::min({ (int)std::ceil(x1), (int)g_colorWidth, g_scissorPx.x1 });
    const int top = std::max((int)y0, g_scissorPx.y0), bottom = std::min({ (int)std::ceil(y1), 1024, g_scissorPx.y1 });
    flushOffFill(ram);  // el fondo, solo en imagenes que se componen asi
    // Si es la copia de la pantalla, se vuelve a sumar al dejarla: Mario Tennis la difumina despues con dos pasadas
    // translucidas desplazadas un pixel (la superficie guardada se queda sin ese difuminado). En la de profundidad, un
    // rectangulo estrecho es el lienzo de los destellos: ahi ya no esta la copia
    if (GpuImage* kept = screenCopyOf(g_colorImg); kept && !kept->background) {
        if (kept->depth && ((w0 >> 14) & 0x3FFu) - ((w1 >> 14) & 0x3FFu) + 16u < g_screenWidth.load()) *kept = {};
        else kept->unhashed = true;
    }
    const int tile = (int)((w1 >> 24) & 7u);
    const float s0 = (int16_t)(st0 >> 16) / 32.f, t0 = (int16_t)(st0 & 0xFFFFu) / 32.f;
    const float dsdx = (int16_t)(step >> 16) / 1024.f / (cyc == 2u ? 4.f : 1.f), dtdy = (int16_t)(step & 0xFFFFu) / 1024.f;
    const TileDesc& t = g_tiles[tile];
    const float ss = shiftScale(t.shifts), ts = shiftScale(t.shiftt);
    const float alongEnd = flip ? y1 - y0 : x1 - x0, acrossEnd = flip ? x1 - x0 : y1 - y0;
    const TexSpan span{ s0 * ss - t.uls / 4.f, (s0 + dsdx * alongEnd) * ss - t.uls / 4.f,
                        t0 * ts - t.ult / 4.f, (t0 + dtdy * acrossEnd) * ts - t.ult / 4.f };
    const int slot = resolveTexture(tile, true, &span);
    const int fromS = g_texFromS, fromT = g_texFromT;
    g_texDirty = true;
    if (!slot) return;
    const TexImage& im = g_textures[slot - 1];
    static bool s_logged = false;
    if (!s_logged) { s_logged = true; RCP_LOGI("RCP: imagen compuesta fuera de pantalla (%u de ancho)", g_colorWidth); }
    auto wrapAt = [](int c, int n, uint8_t mode) {
        if (mode == 2) return std::min(std::max(c, 0), n - 1);
        if (mode == 1) { const int m = ((c % (2 * n)) + 2 * n) % (2 * n); return m < n ? m : 2 * n - 1 - m; }
        return ((c % n) + n) % n;
    };
    for (int y = top; y < bottom; ++y)
        for (int x = left; x < right; ++x) {
            const float along = flip ? y - y0 : x - x0, across = flip ? x - x0 : y - y0;
            const int u = wrapAt((int)std::floor((s0 + dsdx * along) * ss - t.uls / 4.f) - fromS, im.w, im.wrapS);
            const int v = wrapAt((int)std::floor((t0 + dtdy * across) * ts - t.ult / 4.f) - fromT, im.h, im.wrapT);
            const uint32_t texel = im.rgba[(size_t)v * im.w + u];
            const float tex[4] = { (texel & 255u) / 255.f, ((texel >> 8) & 255u) / 255.f, ((texel >> 16) & 255u) / 255.f, (texel >> 24) / 255.f };
            writeCombined(ram, (uint32_t)x, (uint32_t)y, tex);
        }
}

// G_TEXRECT sobre una imagen de 8 bits: Yoshi's Story compone asi cada capa de fondo (casillas CI8 en una imagen de
// 336x256 que despues pinta con G_BG_1CYC). Se escriben los indices tal cual, sin pasar por la paleta
static void indexedTexRect(const uint8_t* r, uint32_t w0, uint32_t w1, uint32_t st0, uint32_t step, bool flip) {
    uint8_t* ram = const_cast<uint8_t*>(r);
    const uint32_t cyc = cycleType();
    const TileDesc& t = g_tiles[(w1 >> 24) & 7u];
    // Con textura de 16 bits es la copia de la cobertura a una imagen de 8 bits (ver coverageFetch): el juego la lee como
    // IA16 y la escribe como IA8 (I4 A4)
    const bool intensity = t.siz == 2u && (t.fmt == 0u || t.fmt == 3u);
    if (cyc == 3u || (t.siz > 1u && !intensity) || !g_colorImg) return;
    float x1 = ((w0 >> 12) & 0xFFFu) / 4.f, y1 = (w0 & 0xFFFu) / 4.f;
    const float x0 = ((w1 >> 12) & 0xFFFu) / 4.f, y0 = (w1 & 0xFFFu) / 4.f;
    if (cyc == 2u) { x1 += 1.f; y1 += 1.f; }
    const int left = std::max((int)x0, g_scissorPx.x0), right = std::min({ (int)std::ceil(x1), (int)g_colorWidth, g_scissorPx.x1 });
    const int top = std::max((int)y0, g_scissorPx.y0), bottom = std::min({ (int)std::ceil(y1), 1024, g_scissorPx.y1 });
    const float s0 = (int16_t)(st0 >> 16) / 32.f, t0 = (int16_t)(st0 & 0xFFFFu) / 32.f;
    const float dsdx = (int16_t)(step >> 16) / 1024.f / (cyc == 2u ? 4.f : 1.f), dtdy = (int16_t)(step & 0xFFFFu) / 1024.f;
    const float ss = shiftScale(t.shifts), ts = shiftScale(t.shiftt);
    // Mascara, espejo y recorte de cada eje
    auto texel = [](float at, int size, int mask, int cm) {
        int c = (int)std::floor(at);
        if ((cm & 2) || mask == 0) c = std::min(std::max(c, 0), size - 1);
        if (mask == 0 || mask > 10) return c;
        const int m = 1 << mask, low = c & (m - 1);
        return ((cm & 1) && (c & m)) ? m - 1 - low : low;
    };
    const int width = std::max(1, ((int)t.lrs - (int)t.uls) / 4 + 1), height = std::max(1, ((int)t.lrt - (int)t.ult) / 4 + 1);
    const bool preSwapped = g_tmemRaw[t.tmem & 511u] != 0;
    for (int y = top; y < bottom; ++y)
        for (int x = left; x < right; ++x) {
            const float along = flip ? y - y0 : x - x0, across = flip ? x - x0 : y - y0;
            const int u = texel((s0 + dsdx * along) * ss - t.uls / 4.f, width, t.masks, t.cms);
            const int v = texel((t0 + dtdy * across) * ts - t.ult / 4.f, height, t.maskt, t.cmt);
            const uint32_t row = t.tmem * 8u + (uint32_t)v * t.line * 8u, swap = (preSwapped && (v & 1)) ? 4u : 0u;
            uint32_t value = g_tmem[((row + (uint32_t)(intensity ? u * 2 : t.siz ? u : u / 2)) ^ swap) & 4095u];
            if (intensity) {
                const uint32_t low = g_tmem[((row + (uint32_t)u * 2u + 1u) ^ swap) & 4095u];
                value = t.fmt == 3u ? ((value & 0xF0u) | (low >> 4)) : ((value & 0xF8u) | (value >> 5));
            }
            else if (t.siz == 0) {
                value = (u & 1) ? (value & 15u) : (value >> 4);
                value = t.fmt == 2 ? (t.palette * 16u + value) : value * 17u;
            }
            if ((g_otherL & 3u) == 1u && value < (g_blendColor & 255u)) continue;
            const uint64_t at = g_colorImg + (uint64_t)y * g_colorWidth + x;
            if (at < 0x00800000u) ram[(uint32_t)at ^ 3u] = (uint8_t)value;
        }
}

// G_FILLRECT en modo relleno sobre una imagen de 8 bits: los cuatro bytes del color se reparten por columnas
static void indexedFill(const uint8_t* r, float x0, float y0, float x1, float y1) {
    uint8_t* ram = const_cast<uint8_t*>(r);
    if (cycleType() != 3u || !g_colorImg) return;
    const int left = std::max((int)x0, g_scissorPx.x0), right = std::min({ (int)x1 + 1, (int)g_colorWidth, g_scissorPx.x1 });
    const int top = std::max((int)y0, g_scissorPx.y0), bottom = std::min({ (int)y1 + 1, 1024, g_scissorPx.y1 });
    for (int y = top; y < bottom; ++y)
        for (int x = left; x < right; ++x) {
            const uint64_t at = g_colorImg + (uint64_t)y * g_colorWidth + x;
            if (at < 0x00800000u) ram[(uint32_t)at ^ 3u] = (uint8_t)(g_fillWord >> (24 - 8 * (int)(at & 3u)));
        }
}

// G_FILLRECT sobre la pantalla reflejada en la RDRAM: el color de relleno, o el combinador (sin textura) en 1 y 2 ciclos
static void mirrorFill(const uint8_t* r, float x0, float y0, float x1, float y1) {
    uint8_t* ram = const_cast<uint8_t*>(r);
    const bool fill = cycleType() >= 2u;
    if (fill) { x1 += 1.f; y1 += 1.f; }
    const int left = std::max((int)x0, g_scissorPx.x0), right = std::min({ (int)std::ceil(x1), (int)g_colorWidth, g_scissorPx.x1 });
    const int top = std::max((int)y0, g_scissorPx.y0), bottom = std::min({ (int)std::ceil(y1), 1024, g_scissorPx.y1 });
    const float none[4] = { 0.f, 0.f, 0.f, 0.f };
    for (int y = top; y < bottom; ++y)
        for (int x = left; x < right; ++x) {
            if (fill) writePixel16(ram, (uint32_t)x, (uint32_t)y, (uint16_t)((x & 1) ? g_fillWord : g_fillWord >> 16));
            else writeCombined(ram, (uint32_t)x, (uint32_t)y, none);
        }
}

// La superficie se copia una vez para todos los lotes seguidos que la leen. Si un rectangulo pisa a otro de la tanda, hay
// que rehacerla (un lote vacio la corta): la consola lee ya pintado lo anterior, y en las estelas de brillos de Mario
// Tennis cada cuadrado borraba los de debajo con el fondo sin ellos
struct ScreenRead { float x0, y0, x1, y1; };
static std::vector<ScreenRead> g_screenRun;
static void cutScreenRun(FrameBuild& f, float x0, float y0, float x1, float y1) {
    if (f.batches.empty() || !(f.batches.back().st.screenTex & 3)) g_screenRun.clear();
    else
        for (const ScreenRead& r : g_screenRun)
            if (x0 < r.x1 && x1 > r.x0 && y0 < r.y1 && y1 > r.y0) {
                f.batches.push_back({ (GLint)f.verts.size(), 0, DrawState{} });
                g_screenRun.clear();
                break;
            }
    g_screenRun.push_back({ x0, y0, x1, y1 });
}

// G_TEXRECT / G_TEXRECTFLIP: rectangulo 2D con textura (textos y HUD). `st0` = S,T iniciales (S10.5) y
// `step` = DsDx,DtDy (S5.10); en FLIP la S avanza en vertical y la T en horizontal.
static void texRect(FrameBuild& f, uint32_t w0, uint32_t w1, uint32_t st0, uint32_t step, bool flip) {
    float x1 = ((w0>>12)&0xFFFu)/4.f, y1 = (w0&0xFFFu)/4.f;
    const float x0 = ((w1>>12)&0xFFFu)/4.f, y0 = (w1&0xFFFu)/4.f;
    const int tile = (int)((w1>>24)&7u);
    float s0 = (int16_t)(st0 >> 16) / 32.f, t0 = (int16_t)(st0 & 0xFFFFu) / 32.f;
    float dsdx = (int16_t)(step >> 16) / 1024.f;
    const float dtdy = (int16_t)(step & 0xFFFFu) / 1024.f;
    const uint32_t cyc = cycleType();
    if (cyc == 2u) dsdx /= 4.f;              // en copia avanza 4 texeles por reloj
    if (cyc >= 2u) { x1 += 1.f; y1 += 1.f; }  // en copia y relleno el borde final esta incluido
    if (!(x1 > x0) || !(y1 > y0)) return;
    DrawState st = rdpState();
    // G_RM_TEX_EDGE (CVG_X_ALPHA con FORCE_BL, opaco): la consola escribe el pixel con cobertura completa en cuanto el
    // alfa llega a 1/8, sin suavizado del VI. Con el corte en la mitad, las letras con degradado de Nagano Olympic
    // Hockey '98 (el mismo valor es color y alfa) perdian las filas de abajo
    if (st.cycle != 2 && st.alphaTest && (g_otherL & 0x5000u) == 0x5000u && (g_otherL & 0x300u) != 0x100u) st.alphaTest = 2;
    // A escala 1:1 la N64 muestra un texel exacto por pixel: a mayor resolucion el filtrado bilineal
    // mezclaria con los texeles vecinos (lineas bajo las letras), asi que se muestrea sin filtrar.
    // Para rectangulos 2D con textura (textos/dialogos), la N64 usa GL_NEAREST siempre, independientemente de G_SETOTHERMODE_H.
    const bool linear = g_isRect ? false : (linearFilter() && cyc != 2u && !(std::fabs(dsdx) == 1.f && std::fabs(dtdy) == 1.f));
    const TileDesc& t = g_tiles[tile];
    const float ss = shiftScale(t.shifts), ts = shiftScale(t.shiftt);
    // La consola muestrea en la esquina del pixel y GL reparte el pixel entero: con paso negativo (imagenes guardadas del
    // reves) todo caia un texel antes, se perdia la primera fila y se repetia la ultima (cifras del reloj de Nagano
    // Olympic Hockey '98 sin el trazo de arriba)
    if (!linear && dsdx < 0.f) s0 -= dsdx;
    if (!linear && dtdy < 0.f) t0 -= dtdy;
    const bool two = st.cycle == 1 && combinerUsesTexel1(g_cc0, g_cc1, 2) && !singleTile(0);
    float tex0W = 1.f, tex0H = 1.f, tex1W = 1.f, tex1H = 1.f;
    int from0S = 0, from0T = 0;
    const ScreenLoad* screen0 = nullptr;
    const ScreenLoad* screen1 = nullptr;
    if (cyc == 2u || combinerUsesTexel(g_cc0, g_cc1, st.cycle == 1 ? 2 : 1)) {
        const float alongEnd = flip ? y1 - y0 : x1 - x0, acrossEnd = flip ? x1 - x0 : y1 - y0;
        screen0 = screenTile(tile);
        if (two) screen1 = screenTile((tile + 1) & 7);
        st.screenTex = (uint8_t)(screenBits(screen0, 0) | screenBits(screen1, 1));
        if (two && !screen1) {
            st.tex1 = resolveTexture((tile + 1) & 7, !linear);
            tex1W = g_texW; tex1H = g_texH;
        }
        const TexSpan span{ s0 * ss - t.uls / 4.f, (s0 + dsdx * alongEnd) * ss - t.uls / 4.f,
                            t0 * ts - t.ult / 4.f, (t0 + dtdy * acrossEnd) * ts - t.ult / 4.f };
        if (!screen0) {
            st.tex = resolveTexture(tile, !linear, &span);
            tex0W = g_texW; tex0H = g_texH; from0S = g_texFromS; from0T = g_texFromT;
        }
        g_texDirty = true;                   // los triangulos vuelven a resolver su propio tile
    }
    const TileDesc& t1 = g_tiles[(tile + 1) & 7];
    const float ss1 = shiftScale(t1.shifts), ts1 = shiftScale(t1.shiftt);
    // La N64 muestrea en la esquina del pixel y GL en su centro
    const float offS = linear ? 0.5f - 0.5f * dsdx : 0.f, offT = linear ? 0.5f - 0.5f * dtdy : 0.f;
    g_stats.rects++;
    if (st.screenTex & 3) cutScreenRun(f, x0, y0, x1, y1);
    pushRect(f, st, x0, y0, x1, y1, [&](float x, float y) {
        const float along = flip ? y - y0 : x - x0, across = flip ? x - x0 : y - y0;
        float u = 0.f, v = 0.f, u1 = 0.f, v1 = 0.f;
        if (st.tex) {
            u = ((s0 + dsdx * along) * ss - t.uls / 4.f - from0S + offS) / tex0W;
            v = ((t0 + dtdy * across) * ts - t.ult / 4.f - from0T + offT) / tex0H;
        }
        if (st.tex1) {
            u1 = ((s0 + dsdx * along) * ss1 - t1.uls / 4.f + offS) / tex1W;
            v1 = ((t0 + dtdy * across) * ts1 - t1.ult / 4.f + offT) / tex1H;
        }
        GlVertex q = screenVertex(x, y, 1.f, 1.f, 1.f, u, v);
        noShade(q);
        if (screen0) {
            q.u = (screen0->x + (s0 + dsdx * along) * ss - t.uls / 4.f + offS) / g_screenW;
            q.v = 1.f - (screen0->y + (t0 + dtdy * across) * ts - t.ult / 4.f + offT) / g_screenH;
        }
        if (screen1) {
            u1 = (screen1->x + (s0 + dsdx * along) * ss1 - t1.uls / 4.f + offS) / g_screenW;
            v1 = 1.f - (screen1->y + (t0 + dtdy * across) * ts1 - t1.ult / 4.f + offT) / g_screenH;
        }
        q.u1 = u1; q.v1 = v1;
        return q;
    });
}

// G_TEXRECT que copia 1:1 una imagen que la GPU dibujo (ver restoreRenderedImage)
static bool restoreTexRect(FrameBuild& f, uint32_t w0, uint32_t w1, uint32_t st0, uint32_t step) {
    const uint32_t cyc = cycleType();
    float x1 = ((w0 >> 12) & 0xFFFu) / 4.f, y1 = (w0 & 0xFFFu) / 4.f, dsdx = (int16_t)(step >> 16) / 1024.f;
    const float x0 = ((w1 >> 12) & 0xFFFu) / 4.f, y0 = (w1 & 0xFFFu) / 4.f;
    if (cyc == 2u) { dsdx /= 4.f; x1 += 1.f; y1 += 1.f; }
    if (cyc == 3u || dsdx != 1.f || (int16_t)(step & 0xFFFFu) != 1024) return false;
    return restoreRenderedImage(f, (int)((w1 >> 24) & 7u), x0, y0, x1, y1, (int16_t)(st0 >> 16) / 32.f, (int16_t)(st0 & 0xFFFFu) / 32.f);
}

// El juego copia con un fondo lo que hay en pantalla a otra imagen y despues lo pinta encogido o desplazado (Majora's Mask
// al amanecer). La GPU no deja esos pixeles en la RDRAM y salian bloques blancos: se guarda la superficie y se pinta esa copia
static void saveSurface(FrameBuild& f, int slot) {
    DrawState mark{}; mark.screenTex = (uint8_t)(4 | (slot ? 128 : 0));
    if (f.batches.empty() || !(f.batches.back().st == mark) || (size_t)f.batches.back().first != f.verts.size())
        f.batches.push_back({ (GLint)f.verts.size(), 0, mark });
}
// Lo mismo hecho con rectangulos: franjas del ancho de la pantalla, en el mismo sitio, de la imagen recien dibujada a otra
static void noteScreenCopy(FrameBuild& f, uint32_t w0, uint32_t w1, uint32_t st0) {
    const uint32_t width = g_screenWidth.load(), rows = (uint32_t)g_screenH;
    if (!g_color16 || g_colorWidth != width || !g_colorImg || !g_drawImage || g_colorImg == g_drawImage
        || mirrorScreen() || rows < 2u || g_colorImg + (uint64_t)width * rows * 2u > 0x00800000u) return;
    const float x0 = ((w1 >> 12) & 0xFFFu) / 4.f, y0 = (w1 & 0xFFFu) / 4.f, x1 = ((w0 >> 12) & 0xFFFu) / 4.f;
    if (x1 - x0 < (float)width - 16.f) return;
    const TileDesc& t = g_tiles[(w1 >> 24) & 7u];
    const TmemSource& source = g_tmemSource[t.tmem & 511u];
    const int64_t from = (int64_t)source.addr + ((int64_t)((int16_t)(st0 & 0xFFFFu) / 32.f - t.ult / 4.f) * source.width
                                                 + (int64_t)((int16_t)(st0 >> 16) / 32.f - t.uls / 4.f)) * 2;
    if (source.width != width || from != (int64_t)g_drawImage + ((int64_t)y0 * width + (int64_t)x0) * 2) return;
    const int slot = screenCopySlot(g_colorImg);
    saveSurface(f, slot);
    g_screenCopies[slot] = { g_colorImg, rows, 0, 0, true, false, g_parseFrame, g_colorImg == g_depthImg || g_colorImg == g_lastDepthImg };
}

// S2DEX2 G_BG_COPY / G_BG_1CYC: un fondo (uObjBg) tomado de la RDRAM. Se dibuja por franjas que caben en la TMEM,
// con la misma decodificacion que el resto de texturas. Resident Evil 2 pinta asi sus escenarios
static void drawBackground(FrameBuild& f, const uint8_t* r, uint32_t bg, bool copy) {
    if (bg == 0 || bg + 40 > 0x00800000u) return;
    const float imageX = rdBE16U(r, bg) / 32.f, imageW = rdBE16U(r, bg + 2) / 4.f;
    const float frameX = rdBE16S(r, bg + 4) / 4.f;
    const float imageY = rdBE16U(r, bg + 8) / 32.f, imageH = rdBE16U(r, bg + 10) / 4.f;
    const float frameY = rdBE16S(r, bg + 12) / 4.f;
    const uint32_t image = resolveAddr(rdBE32(r, bg + 16));
    const uint8_t fmt = rdByte(r, bg + 22), siz = rdByte(r, bg + 23);
    const float scaleX = copy ? 1.f : rdBE16U(r, bg + 28) / 1024.f, scaleY = copy ? 1.f : rdBE16U(r, bg + 30) / 1024.f;
    const int width = (int)imageW, height = (int)imageH;
    if (fmt > 4 || siz > 2 || width < 1 || width > 1024 || height < 1 || height > 1024 || !(scaleX > 0.f) || !(scaleY > 0.f)) return;
    // El microcodigo no pinta, en 1CYC, mas marco que la imagen entre su escala (comprobado con el S2DEX2 original)
    const float frameW = copy ? rdBE16U(r, bg + 6) / 4.f : std::min(rdBE16U(r, bg + 6) / 4.f, imageW / scaleX);
    const float frameH = copy ? rdBE16U(r, bg + 14) / 4.f : std::min(rdBE16U(r, bg + 14) / 4.f, imageH / scaleY);
    const bool flipped = (rdBE16U(r, bg + 26) & 1u) != 0;  // G_BG_FLAG_FLIPS
    const uint32_t screenWidth = g_screenWidth.load();
    const bool wholeImage = fmt == 0 && siz == 2 && (uint32_t)width == screenWidth && !flipped && imageX == 0.f && imageY == 0.f;
    const bool oneToOne = frameX == 0.f && frameY == 0.f && scaleX == 1.f && scaleY == 1.f;
    const uint32_t imageBytes = (uint32_t)width * (uint32_t)height * 2u;
    if (wholeImage && image && image + (uint64_t)imageBytes <= 0x00800000u) {
        if (oneToOne && g_color16 && g_colorWidth == screenWidth && g_colorImg && g_colorImg != image && shownImage(image)
            && !shownImage(g_colorImg) && g_colorImg + (uint64_t)imageBytes <= 0x00800000u) {
            const int slot = screenCopySlot(g_colorImg);
            saveSurface(f, slot);
            g_screenCopies[slot] = { g_colorImg, (uint32_t)height, 0, 0, false, false, g_parseFrame, false, true };
            g_screenCopies[slot].hash = gpuImageHash(r, g_screenCopies[slot]);
        } else if (!copy && !oneToOne && image != g_colorImg && screenCopyOf(image)
                   && gpuImageHash(r, *screenCopyOf(image)) == screenCopyOf(image)->hash) {
            DrawState st = rdpState();
            st.screenTex = (uint8_t)(screenCopyOf(image) == &g_screenCopies[1] ? 8 | 128 : 8);
            pushRect(f, st, frameX, frameY, frameX + frameW, frameY + frameH, [&](float x, float y) {
                GlVertex q = screenVertex(x, y, 1.f, 1.f, 1.f, (x - frameX) * scaleX / g_screenW, 1.f - (y - frameY) * scaleY / g_screenH);
                noShade(q);
                return q;
            });
            g_stats.rects++;
            return;
        }
    }
    if (fmt == 0 && siz == 2 && imageX == 0.f && imageY == 0.f && frameX == 0.f && frameY == 0.f && scaleX == 1.f && scaleY == 1.f
        && !(rdBE16U(r, bg + 26) & 1u) && (copy || !blendsWithMemory()) && restoreBackgroundImage(f, image, (uint32_t)width, frameW, frameH)) return;
    if (g_lastDepthImg != 0 && g_colorImg == g_lastDepthImg) return;  // copia del fondo de profundidad
    const uint32_t rowBytes = (((uint32_t)width << siz) + 1u) >> 1, stride = (rowBytes + 7u) & ~7u;
    // Copia a una imagen que no es de pantalla (otro ancho): el juego usa el RDP para mover datos en memoria
    // (Resident Evil 2 con sus videos), asi que se hace en la RDRAM y no se dibuja
    const uint32_t screen = g_screenWidth.load();
    if (copy && siz == 2 && g_colorWidth && g_colorWidth != screen && g_colorWidth * 2u != screen && g_colorWidth != 320u && g_colorWidth != 640u) {
        uint8_t* ram = const_cast<uint8_t*>(r);
        const int columns = std::min((int)frameW, (int)g_colorWidth - (int)frameX);
        for (int y = 0; y < (int)frameH && frameX >= 0.f && frameY >= 0.f; ++y) {
            const uint32_t from = image + ((uint32_t)((int)imageY + y) % (uint32_t)height) * rowBytes;
            const uint32_t to = g_colorImg + ((uint32_t)((int)frameY + y) * g_colorWidth + (uint32_t)frameX) * 2u;
            if (to + g_colorWidth * 2u > 0x00800000u) break;
            for (int x = 0; x < columns; ++x) {
                const uint32_t a = from + (uint32_t)(((int)imageX + x) % width) * 2u, b = to + (uint32_t)x * 2u;
                if (a + 2u > 0x00800000u) break;
                *reinterpret_cast<uint16_t*>(ram + (b ^ 2u)) = *reinterpret_cast<const uint16_t*>(ram + (a ^ 2u));
            }
        }
        if (frameX == 0.f && frameY == 0.f && columns > 0 && (uint32_t)columns * (uint32_t)frameH >= 64000u) {  // un fondo entero
            claimMemoryFrame(g_colorImg, (uint32_t)columns * (uint32_t)frameH);
            g_memBackgrounds = true;
        }
        return;
    }
    const int rows = (int)((fmt == 2 ? 2048u : 4096u) / stride);
    if (rows < 1 || image == 0 || image + (uint64_t)rowBytes * height > 0x00800000u) return;
    const bool flip = (rdBE16U(r, bg + 26) & 1u) != 0;  // G_BG_FLAG_FLIPS
    const TileDesc saved = g_tiles[7];
    DrawState st = rdpState();
    // El fondo se repite en los dos ejes: el desplazamiento de la camara empieza en cualquier punto de la imagen (Yoshi's
    // Story, 336x256) y el marco sigue por el principio al llegar al borde. Las franjas se cuentan desde arriba de la
    // imagen: asi son las mismas con cualquier desplazamiento y la cache de texturas las reutiliza
    const float frameRight = frameX + frameW, frameBottom = frameY + frameH;
    float y = frameY, v = std::fmod(imageY, (float)height);
    for (int strips = 0; y < frameBottom - 0.01f && strips < 1024; ++strips) {
        const int top = ((int)(v + 0.01f) / rows) * rows, n = std::min(rows, height - top);  // margen: v acumula en float
        const float y1 = std::min(frameBottom, y + (top + n - v) / scaleY);
        g_tmemBigAt = ~0u;
        for (int line = 0; line < n; ++line) tmemCopy(r, image + (uint32_t)(top + line) * rowBytes, (uint32_t)line * stride, rowBytes);
        TileDesc& t = g_tiles[7];
        t = {};
        t.fmt = fmt; t.siz = siz; t.line = (uint16_t)(stride / 8u); t.palette = (uint8_t)(rdBE16U(r, bg + 24) & 15u);
        t.cms = t.cmt = 2; t.lrs = (uint16_t)((width - 1) * 4); t.lrt = (uint16_t)((n - 1) * 4);
        st.tex = resolveTexture(7, true);
        float x = frameX, u = std::fmod(imageX, (float)width);
        for (int parts = 0; x < frameRight - 0.01f && parts < 64; ++parts) {
            const float x1 = std::min(frameRight, x + (width - u) / scaleX);
            const float left = flip ? frameX + frameRight - x1 : x, right = flip ? frameX + frameRight - x : x1;
            g_stats.rects++;
            pushRect(f, st, left, y, right, y1, [&](float px, float py) {
                const float along = flip ? frameX + frameRight - px : px;
                return screenVertex(px, py, 1.f, 1.f, 1.f, (u + (along - x) * scaleX) / g_texW, (v + (py - y) * scaleY - top) / g_texH);
            });
            x = x1; u = 0.f;
        }
        v += (y1 - y) * scaleY; y = y1;
        if (v >= height - 0.01f) v = 0.f;
    }
    g_tiles[7] = saved;
    g_texDirty = true;
}

// ---- Objetos 2D de S2DEX --------------------------------------------------------------------------------------------
struct ObjMatrix { float a = 1.f, b = 0.f, c = 0.f, d = 1.f, x = 0.f, y = 0.f, scaleX = 1.f, scaleY = 1.f; };
static ObjMatrix g_objMtx;
static uint32_t g_objStatus[4] = {};  // G_SELECT_DL: que texturas dice el juego que ya estan cargadas
static uint32_t g_objHalf[2] = {};    // G_RDPHALF_0 que precede a G_SELECT_DL

// gSPObjMatrix (A, B, C, D en 16.16, despues X, Y y las escalas base) o gSPObjSubMatrix (solo lo segundo)
static void loadObjectMatrix(const uint8_t* r, uint32_t at, bool full) {
    if (at == 0 || at + 24u > 0x00800000u) return;
    if (full) {
        g_objMtx.a = (int32_t)rdBE32(r, at) / 65536.f; g_objMtx.b = (int32_t)rdBE32(r, at + 4) / 65536.f;
        g_objMtx.c = (int32_t)rdBE32(r, at + 8) / 65536.f; g_objMtx.d = (int32_t)rdBE32(r, at + 12) / 65536.f;
        at += 16u;
    }
    g_objMtx.x = rdBE16S(r, at) / 4.f; g_objMtx.y = rdBE16S(r, at + 2) / 4.f;
    g_objMtx.scaleX = std::max(1, (int)rdBE16U(r, at + 4)) / 1024.f; g_objMtx.scaleY = std::max(1, (int)rdBE16U(r, at + 6)) / 1024.f;
}

// uObjSprite: una imagen ya cargada en la TMEM. `mode`: 0 = rectangulo, 1 = rectangulo movido por la submatriz
// (G_OBJ_RECTANGLE_R), 2 = sprite girado y escalado por la matriz entera
static void drawObject(FrameBuild& f, const uint8_t* r, uint32_t at, int mode) {
    if (at == 0 || at + 24u > 0x00800000u) return;
    const float objX = rdBE16S(r, at) / 4.f, objY = rdBE16S(r, at + 8) / 4.f;
    const float scaleW = rdBE16U(r, at + 2) / 1024.f, scaleH = rdBE16U(r, at + 10) / 1024.f;
    const float imageW = rdBE16U(r, at + 4) / 32.f, imageH = rdBE16U(r, at + 12) / 32.f;
    const uint8_t fmt = rdByte(r, at + 20), siz = rdByte(r, at + 21), flags = rdByte(r, at + 23);
    const int width = (int)std::ceil(imageW), height = (int)std::ceil(imageH);
    if (fmt > 4 || siz > 3 || width < 1 || width > 1024 || height < 1 || height > 1024 || !(scaleW > 0.f) || !(scaleH > 0.f)) return;
    const TileDesc saved = g_tiles[7];
    TileDesc& t = g_tiles[7];
    t = {};
    t.fmt = fmt; t.siz = siz; t.line = (uint16_t)(rdBE16U(r, at + 16) & 511u); t.tmem = (uint16_t)(rdBE16U(r, at + 18) & 511u);
    t.palette = (uint8_t)(rdByte(r, at + 22) & 15u);
    t.cms = t.cmt = 2; t.lrs = (uint16_t)((width - 1) * 4); t.lrt = (uint16_t)((height - 1) * 4);
    g_tmemBigAt = ~0u;
    DrawState st = rdpState();
    st.tex = resolveTexture(7);
    float x0 = objX, y0 = objY, x1 = objX + imageW / scaleW, y1 = objY + imageH / scaleH;
    if (mode == 1) {
        x0 = g_objMtx.x + objX / g_objMtx.scaleX; y0 = g_objMtx.y + objY / g_objMtx.scaleY;
        x1 = x0 + imageW / scaleW / g_objMtx.scaleX; y1 = y0 + imageH / scaleH / g_objMtx.scaleY;
    }
    const float u0 = (flags & 0x01u) ? imageW : 0.f, u1 = imageW - u0;   // G_OBJ_FLAG_FLIPS
    const float v0 = (flags & 0x10u) ? imageH : 0.f, v1 = imageH - v0;   // G_OBJ_FLAG_FLIPT
    auto corner = [&](float x, float y, float u, float v) {
        const float px = mode == 2 ? g_objMtx.a * x + g_objMtx.b * y + g_objMtx.x : x;
        const float py = mode == 2 ? g_objMtx.c * x + g_objMtx.d * y + g_objMtx.y : y;
        return screenVertex(px, py, 1.f, 1.f, 1.f, u / g_texW, v / g_texH);
    };
    const GlVertex q00 = corner(x0, y0, u0, v0), q10 = corner(x1, y0, u1, v0), q01 = corner(x0, y1, u0, v1), q11 = corner(x1, y1, u1, v1);
    const GlVertex quad[6] = { q00, q10, q01, q10, q11, q01 };
    g_stats.rects++;
    appendVerts(f, st, quad, 6, g_scissor);
    g_tiles[7] = saved;
    g_texDirty = true;
}

// Numero que tiene en S2DEX2 (F3DEX_GBI_2) la orden de objetos `op`, o 0 si no lo es. El S2DEX 1.x usa otros codigos
static uint32_t objectOpcode(bool f2, uint32_t w0) {
    const uint32_t op = w0 >> 24;
    // 0xDC es tambien G_MOVEMEM (la ventana grafica, indice 8): como matriz de objetos solo los indices 0 y 2
    if (f2) return (op >= 0x01u && op <= 0x0Bu && op != 0x03u) || op == 0xDAu || (op == 0xDCu && ((w0 & 0xFFu) == 0u || (w0 & 0xFFu) == 2u)) ? op : 0u;
    switch (op) {
        case 0x01u: return 0x09u;  case 0x02u: return 0x0Au;  case 0x03u: return 0x01u;  case 0x04u: return 0x02u;
        case 0x05u: return 0xDCu;  case 0xB0u: return 0x04u;  case 0xB1u: return 0x0Bu;  case 0xB2u: return 0xDAu;
        case 0xC1u: return 0x05u;  case 0xC2u: return 0x06u;  case 0xC3u: return 0x07u;  case 0xC4u: return 0x08u;
        default: return 0u;
    }
}

static void objectCommand(FrameBuild& f, const uint8_t* r, uint32_t op, uint32_t w0, uint32_t at) {
    if (op == 0x09u || op == 0x0Au) drawBackground(f, r, at, op == 0x0Au);
    else if (op == 0x01u) drawObject(f, r, at, 0);
    else if (op == 0xDAu) drawObject(f, r, at, 1);
    else if (op == 0x02u) drawObject(f, r, at, 2);
    else if (op == 0x05u) loadObjectTexture(r, at);
    else if (op >= 0x06u && op <= 0x08u) {  // uObjTxSprite: la textura y el sprite que la usa
        loadObjectTexture(r, at);
        drawObject(f, r, at + 24u, op == 0x06u ? 2 : op == 0x07u ? 0 : 1);
    } else if (op == 0xDCu) loadObjectMatrix(r, at, (w0 & 0xFFu) == 0u);  // indice 0 = matriz, 2 = submatriz
}

// G_SPRITE2D_* (Fast3D y F3DEX 1): una imagen (uSprite) en la RDRAM que se pinta entera en un rectangulo, a la escala y
// con los volteos de G_SPRITE2D_SCALEFLIP. Wipeout 64 compone asi sus menus. Se carga por franjas que caben en la TMEM
static void drawSprite2D(FrameBuild& f, const uint8_t* r, uint32_t at, float scaleX, float scaleY, bool flipX, bool flipY,
                         float frameX, float frameY) {
    if (at == 0 || at + 24u > 0x00800000u) return;
    const uint32_t image = resolveAddr(rdBE32(r, at)), tlut = rdBE32(r, at + 4);
    const int texelStride = rdBE16S(r, at + 8), width = rdBE16S(r, at + 10), height = rdBE16S(r, at + 12);
    const uint8_t fmt = rdByte(r, at + 14), siz = rdByte(r, at + 15);
    const int offS = rdBE16S(r, at + 16), offT = rdBE16S(r, at + 18);
    if (fmt > 4 || siz > 2 || width < 1 || width > 1024 || height < 1 || height > 1024 || texelStride < 1 || texelStride > 2048 ||
        offS < 0 || offT < 0 || image == 0 || !(scaleX > 0.f) || !(scaleY > 0.f)) return;
    if (fmt == 2 && tlut != 0) {
        const uint32_t src = resolveAddr(tlut), count = siz == 0 ? 16u : 256u;
        for (uint32_t i = 0; i < count && src + i * 2u + 2u <= 0x00800000u; ++i) g_tlut[i] = rdBE16U(r, src + i * 2u);
    }
    const uint32_t pitch = (((uint32_t)texelStride << siz) + 1u) >> 1, first = ((uint32_t)offS << siz) >> 1;
    const int odd = siz == 0 ? (offS & 1) : 0;
    const uint32_t rowBytes = (((uint32_t)(width + odd) << siz) + 1u) >> 1, stride = (rowBytes + 7u) & ~7u;
    const int rows = (int)((fmt == 2 ? 2048u : 4096u) / stride);
    if (rows < 1 || image + (uint64_t)pitch * (offT + height) > 0x00800000u) return;
    const TileDesc saved = g_tiles[7];
    const uint32_t savedH = g_otherH;
    if (fmt == 2 && tlutType() < 2u) g_otherH = (g_otherH & ~(3u << 14)) | (2u << 14);  // TEXTLUT: RGBA16
    DrawState st = rdpState();
    const bool point = scaleX == 1.f && scaleY == 1.f;
    for (int top = 0; top < height; top += rows) {
        const int n = std::min(rows, height - top);
        for (int y = 0; y < n; ++y) tmemCopy(r, image + (uint32_t)(offT + top + y) * pitch + first, (uint32_t)y * stride, rowBytes);
        TileDesc& t = g_tiles[7];
        t = {};
        t.fmt = fmt; t.siz = siz; t.line = (uint16_t)(stride / 8u);
        t.cms = t.cmt = 2; t.lrs = (uint16_t)((width + odd - 1) * 4); t.lrt = (uint16_t)((n - 1) * 4);
        st.tex = resolveTexture(7, point);
        const float w = width / scaleX, h = height / scaleY;
        const float a = (flipY ? height - top - n : top) / scaleY, b = (flipY ? height - top : top + n) / scaleY;
        g_stats.rects++;
        pushRect(f, st, frameX, frameY + a, frameX + w, frameY + b, [&](float x, float y) {
            const float u = (x - frameX) * scaleX, v = (y - frameY) * scaleY;
            return screenVertex(x, y, 1.f, 1.f, 1.f, (odd + (flipX ? width - u : u)) / g_texW, ((flipY ? height - v : v) - top) / g_texH);
        });
    }
    g_tiles[7] = saved;
    g_otherH = savedH;
    g_texDirty = true;
}

// ---- Ordenes del RDP que genera un microcodigo emulado (rsp_lle) ------------------------------------------------------
// Triangulo del RDP (0x08..0x0F): tres bordes en subpixeles y, segun los bits del codigo, color, textura y profundidad como
// valor inicial mas derivadas. Se reconstruyen sus vertices y sigue el mismo camino que los demas triangulos
static uint32_t rdpTriangleWords(uint32_t op) { return 8u + ((op & 4u) ? 16u : 0u) + ((op & 2u) ? 16u : 0u) + ((op & 1u) ? 4u : 0u); }
static void rdpTriangle(FrameBuild& f, const uint32_t* w) {
    const uint32_t op = (w[0] >> 24) & 0x3Fu;
    auto quarter = [](uint32_t v) { return (float)((int32_t)(v << 18) >> 18) / 4.f; };
    auto edge = [](uint32_t v) { return (float)((int32_t)(v << 4) >> 4) / 65536.f; };
    auto slope = [](uint32_t v) { return (float)((int32_t)(v << 2) >> 2) / 65536.f; };
    const float yl = quarter(w[0]), ym = quarter(w[1] >> 16), yh = quarter(w[1]);
    const float xl = edge(w[2]), dl = slope(w[3]), xh = edge(w[4]), dh = slope(w[5]), xm = edge(w[6]), dm = slope(w[7]);
    if (!(yl > yh)) return;
    const float y0 = std::floor(yh);  // los coeficientes valen en la linea entera donde empieza el triangulo
    struct Attr { float base = 0.f, dx = 0.f, de = 0.f; };
    auto pair = [](uint32_t whole, uint32_t fraction, bool high) {
        const uint32_t v = high ? (whole & 0xFFFF0000u) | (fraction >> 16) : (whole << 16) | (fraction & 0xFFFFu);
        return (float)(int32_t)v / 65536.f;
    };
    auto block = [&](const uint32_t* s, int k) {  // cuatro valores: enteros en s[0..3], fracciones en s[4..7], derivada por borde en s[8..]
        const int at = k >> 1; const bool high = (k & 1) == 0;
        return Attr{ pair(s[at], s[at + 4], high), pair(s[at + 2], s[at + 6], high), pair(s[at + 8], s[at + 12], high) };
    };
    const uint32_t* next = w + 8;
    Attr shade[4], tex[3], depth;
    const bool shaded = (op & 4u) != 0, textured = (op & 2u) != 0, zed = (op & 1u) != 0;
    if (shaded) { for (int k = 0; k < 4; ++k) shade[k] = block(next, k); next += 16; }
    if (textured) { for (int k = 0; k < 3; ++k) tex[k] = block(next, k); next += 16; }
    if (zed) depth = { (int32_t)next[0] / 65536.f, (int32_t)next[1] / 65536.f, (int32_t)next[2] / 65536.f };

    const int tile = (int)((w[0] >> 16) & 7u);
    const uint32_t level = (w[0] >> 19) & 7u;
    if (tile != g_texTile || textured != g_texOn || level != g_texLevel) { g_texTile = tile; g_texOn = textured; g_texLevel = level; g_texDirty = true; }
    const uint32_t cyc = cycleType();
    DrawState st = rdpState();
    float fill[4] = { 1.f, 1.f, 1.f, 1.f };
    if (cyc == 3u) {
        st = DrawState{}; st.cc0 = CC_SHADE0; st.cc1 = CC_SHADE1;
        fill[0] = g_fillR; fill[1] = g_fillG; fill[2] = g_fillB;
        if (g_color32) { fill[0] = (g_fillWord >> 24) / 255.f; fill[1] = ((g_fillWord >> 16) & 0xFFu) / 255.f; fill[2] = ((g_fillWord >> 8) & 0xFFu) / 255.f; }
    }
    const bool primZ = (g_otherL & 4u) != 0;  // G_ZS_PRIM
    st.depthTest = cyc < 2u && (zed || primZ) && (g_otherL & 0x30u);
    st.depthCmp = st.depthTest && (g_otherL & 0x10u) != 0;
    st.depthWrite = st.depthTest && (g_otherL & 0x20u) != 0;
    st.decal = st.depthTest && ((g_otherL >> 10) & 3u) == ZMODE_DECAL;
    st.zStrict = primZ && st.depthCmp && ((g_otherL >> 10) & 3u) == 0u;  // como en pushTri
    if (st.depthTest) g_stats.zbTris++;
    const bool useTexture = textured && cyc != 3u && (cyc == 2u || combinerUsesTexel(g_cc0, g_cc1, st.cycle == 1 ? 2 : 1));
    bool two = false;
    if (useTexture) {
        two = st.cycle == 1 && combinerUsesTexel1(g_cc0, g_cc1, 2) && !singleTile(g_texLevel);
        if (g_texDirty) {
            g_curTex1 = 0;
            if (two) { g_curTex1 = resolveTexture((g_texTile + 1) & 7); g_tex1W = g_texW; g_tex1H = g_texH; }
            g_curTex = resolveTexture(g_texTile); g_texDirty = false;
        }
        st.tex = g_curTex; g_stats.texTris++;
        if (two) st.tex1 = g_curTex1;
    }
    const bool persp = (g_otherH & OTHERH_TEXTPERSP) != 0;
    const TileDesc& t0 = g_tiles[g_texTile]; const TileDesc& t1 = g_tiles[(g_texTile + 1) & 7];
    const float half = linearFilter() && cyc != 2u ? 0.5f : 0.f;
    const float ss0 = shiftScale(t0.shifts), ts0 = shiftScale(t0.shiftt), ss1 = shiftScale(t1.shifts), ts1 = shiftScale(t1.shiftt);
    auto vertex = [&](float x, float y) {
        const float down = y - y0, along = x - (xh + dh * down);
        auto at = [&](const Attr& a) { return a.base + a.de * down + a.dx * along; };
        auto color = [&](int k) { return shaded ? std::max(0.f, std::min(1.f, at(shade[k]) / 255.f)) : fill[k]; };
        GlVertex q{ x / (g_screenW * 0.5f) - 1.f, 1.f - y / (g_screenH * 0.5f), 0.f, 1.f, color(0), color(1), color(2), color(3), 0.f, 0.f, 0.f, 0.f };
        const float z = primZ ? (float)(g_primDepth >> 16) : at(depth);
        q.z = std::max(-1.f, std::min(st.zStrict ? 1.f - 1.f / 8192.f : 1.f, z / 16383.5f - 1.f));
        if (useTexture) {
            float s = at(tex[0]) / 32.f, t = at(tex[1]) / 32.f;
            if (persp) {
                const float inverse = std::max(at(tex[2]), 0.25f), k = 32768.f / inverse;
                s *= k; t *= k; q.w = k;
            }
            q.u = (s * ss0 - t0.uls / 4.f + half) / g_texW; q.v = (t * ts0 - t0.ult / 4.f + half) / g_texH;
            q.u1 = (s * ss1 - t1.uls / 4.f + half) / g_tex1W; q.v1 = (t * ts1 - t1.ult / 4.f + half) / g_tex1H;
            q.x *= q.w; q.y *= q.w; q.z *= q.w;
        }
        return q;
    };
    auto major = [&](float y) { return xh + dh * (y - y0); };
    const float middle = std::max(yh, std::min(yl, ym));
    const float hTop = major(yh), mTop = xm + dm * (yh - y0), hMid = major(middle), hBottom = major(yl);
    // Cada tramo se cierra con su propio borde menor: el superior acaba en XM y el inferior sale de XL
    const float mMid = xm + dm * (middle - y0), lMid = xl, lBottom = xl + dl * (yl - middle);
    auto triangle = [&](float ax, float ay, float bx, float by, float cx, float cy) {
        if (std::fabs((bx - ax) * (cy - ay) - (cx - ax) * (by - ay)) < 0.002f) return;
        const GlVertex v[3] = { vertex(ax, ay), vertex(bx, by), vertex(cx, cy) };
        appendVerts(f, st, v, 3, g_scissor);
    };
    const bool sharpTop = std::fabs(hTop - mTop) < 0.75f, sharpBottom = std::fabs(hBottom - lBottom) < 0.75f;
    // Lo normal. Cada borde se sigue hasta donde dicen sus coeficientes, no hasta un vertice comun: en los triangulos grandes
    // las pendientes no llegan exactas, y la cuerda se separaba del borde del vecino (rendijas de un pixel a trazos en el
    // cielo de World Driver Championship). Las esquinas que coinciden dan triangulos sin area, que `triangle` descarta
    if (middle > yh && middle < yl && sharpTop && sharpBottom) {
        triangle(hTop, yh, mMid, middle, lMid, middle); triangle(hTop, yh, lMid, middle, lBottom, yl); triangle(hTop, yh, lBottom, yl, hBottom, yl);
        return;
    }
    if (middle > yh) { triangle(hTop, yh, mTop, yh, mMid, middle); triangle(hTop, yh, mMid, middle, hMid, middle); }
    if (yl > middle) { triangle(hMid, middle, lMid, middle, lBottom, yl); triangle(hMid, middle, lBottom, yl, hBottom, yl); }
}

// Suma de control de los primeros 4 KB de un microcodigo grafico, con memoria de los ultimos vistos
static uint32_t microcodeCrc(const uint8_t* rdram, uint32_t text) {
    text &= 0x007FFFF8u;
    if (text == 0 || text + 4096u > 0x00800000u) return 0;
    static uint32_t s_at[4] = {}, s_head[4][4] = {}, s_crc[4] = {}; static int s_next = 0;
    uint32_t head[4]; std::memcpy(head, rdram + text, 8); std::memcpy(head + 2, rdram + text + 0x800u, 8);
    for (int i = 0; i < 4; ++i) if (s_at[i] == text && !std::memcmp(s_head[i], head, 16)) return s_crc[i];
    uint32_t crc = 0xFFFFFFFFu;
    for (uint32_t i = 0; i < 4096u; ++i) { crc ^= rdram[text + i]; for (int k = 0; k < 8; ++k) crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u))); }
    crc = ~crc;
    const int slot = s_next++ & 3;
    s_at[slot] = text; std::memcpy(s_head[slot], head, 16); s_crc[slot] = crc;
    static int s_logs = 0;
    if (s_logs < 12) { ++s_logs; RCP_LOGI("RCP microcodigo grafico: suma %08X", crc); }
    return crc;
}

// Microcodigos propios que solo se pueden dibujar emulando el RSP
extern "C" int rcp_hle_needs_rsp(const uint8_t* rdram) {
    if (!rdram) return 0;
    const uint32_t crc = microcodeCrc(rdram, rcp_hle_read_dmem(0xFD0u));
#ifdef N64_WINDOWS
    static const bool s_all = std::getenv("N64_LLE") != nullptr;  // depuracion: todos los graficos con el RSP emulado
    if (s_all) return 1;
#endif
    static const uint32_t kOwn[] = { 0x23FEF05Fu, 0x6859BF8Eu, 0xDA51CCDBu,   // Factor 5: Battle for Naboo, Indiana Jones, Rogue Squadron
                                       0x553538CCu,                              // Boss Game: World Driver Championship
                                       0xFD73A805u,                              // ZSortp: Michael Owen's WLS 2000
                                       // Kronos (Dark Rift): sin nombre en sus datos, se leia como Fast3D y el lector seguia
                                       // por la memoria hasta otra lista; al cargar el combate acababa en una sin
                                       // G_RDPFULLSYNC, el aviso DP no llegaba y el juego se paraba
                                       0x2BDCFC8Au };
    if (crc == 0xFD73A805u) g_keepSurface = true;
    for (uint32_t known : kOwn) if (known == crc) return 1;
    return 0;
}

// La seccion de datos del microcodigo lleva su nombre: "RSP SW Version: 2.0..." (Fast3D),
// "RSP Gfx ucode F3DEX 1.23" (F3DEX 1.x) o "RSP Gfx ucode F3DEX fifo 2.08" (F3DEX2). El S2DEX2 de Zelda pone otra cosa en
// lugar de "ucode" ("RSP Gfx[Safe] S2DEX"), asi que la marca es solo "RSP Gfx": la primera es la del microcodigo cargado
static Ucode detectUcode(const uint8_t* rdram, uint32_t data, uint32_t size) {
    g_s2dex = g_lineUcode = g_cbfd = g_flx = g_fam = g_noNear = false;
    if (data == 0) return UCODE_FAST3D;
    size = std::min(size ? size : 0x800u, 0x1000u);
    if (data + size > 0x00800000u) return UCODE_FAST3D;
    char text[0x1000];
    for (uint32_t i = 0; i < size; ++i) { const uint8_t c = rdByte(rdram, data + i); text[i] = (c >= 32 && c < 127) ? (char)c : '\n'; }
    const char tag[] = "RSP Gfx";
    const char* end = text + size;
    const char* found = std::search(text, const_cast<char*>(end), tag, tag + sizeof(tag) - 1);
    if (found == end) return UCODE_FAST3D;
    const char* from = found + sizeof(tag) - 1;
    if (end - from > 7 && std::string(from, 7) == " ucode ") from += 7;
    const std::string name(from, std::find(from, end, '\n'));
    g_s2dex = name.find("S2DEX") != std::string::npos;
    // Solo Conker carga F3DEXBG, y su otro microcodigo ("F3DEX.NoN", el que pone a mitad de la lista) usa las mismas ordenes
    static bool s_conker = false;
    s_conker = s_conker || name.find("F3DEXBG") != std::string::npos;
    g_cbfd = s_conker && name.find("F3DEX") != std::string::npos;
    g_cbfdBg = name.find("F3DEXBG") != std::string::npos;
    if (g_cbfd) {  // al cargar el microcodigo se reponen sus datos: sin luces y con la escala de fabrica
        g_cbfdLights = 0;
        std::memset(g_cbfdLightRam, 0, sizeof(g_cbfdLightRam));
        for (uint32_t i = 0; i < sizeof(g_cbfdCoord); ++i) g_cbfdCoord[i] = data + 0x200u <= 0x00800000u ? rdByte(rdram, data + 0x1D0u + i) : 0;
    }
    g_flx = name.find("F3DFLX") != std::string::npos;
    g_fam = name.find("F3DAM") != std::string::npos;
    g_noNear = name.find(".NoN") != std::string::npos;
    g_lineUcode = name.find("L3DEX") != std::string::npos;  // en el de lineas, 0xB5 dibuja lineas y no cuadrilateros
    const bool v2 = name.find("fifo 2") != std::string::npos || name.find("xbus 2") != std::string::npos ||
                    name.find("F3DEX2") != std::string::npos || name.find("F3DZEX") != std::string::npos;
    static std::vector<std::string> s_seen;
    if (std::find(s_seen.begin(), s_seen.end(), name) == s_seen.end()) { s_seen.push_back(name); RCP_LOGI("RCP microcodigo: %s -> %s", name.c_str(), v2 ? "F3DEX2" : "F3DEX"); }
    return v2 ? UCODE_F3DEX2 : UCODE_F3DEX;
}

// Lista de comandos del RDP que la CPU envia directamente (osDpSetNextBuffer: DPC_START/DPC_END). Se ejecuta con el mismo
// interprete que una tarea grafica, sin cabecera de tarea: direccion fisica y longitud en bytes (0 = no es una lista)
static uint32_t g_rdpListAddr = 0, g_rdpListBytes = 0;
// La ultima tarea grafica termino con G_RDPFULLSYNC (o no se pudo leer entera): solo entonces el RDP avisa con DP. Una lista
// sin sincronizacion completa (Knife Edge) no genera esa interrupcion y su planificador se detiene si llega una de mas
static std::atomic<bool> g_taskFullSync{ true };
extern "C" bool rcp_hle_task_full_sync(void) { return g_taskFullSync.load(); }
static Ucode g_lastUcode = UCODE_FAST3D;
extern "C" void rcp_hle_submit_task(const uint8_t* rdram, size_t rdramSize);
extern "C" void rcp_hle_submit_rdp_list(const uint8_t* rdram, uint32_t physAddr, uint32_t bytes) {
    if (!rdram || physAddr == 0 || bytes < 8u || physAddr + bytes > 0x00800000u) return;
    {
        std::lock_guard<std::mutex> parseLock(g_parseMutex);
        g_rdpListAddr = physAddr; g_rdpListBytes = bytes;
    }
    rcp_hle_submit_task(rdram, 0x00800000u);
    std::lock_guard<std::mutex> parseLock(g_parseMutex);
    g_rdpListAddr = 0; g_rdpListBytes = 0;
}

// Ordenes del microcodigo emulado, con el codigo de las de siempre (0xC0 | orden) y los rectangulos con textura en tres pasos
static std::vector<uint32_t> g_stream;  // protegido por g_parseMutex; vacio = no hay
extern "C" void rcp_hle_submit_rdp_stream(const uint8_t* rdram, const uint32_t* words, size_t count) {
    if (!rdram || !words || count < 2u) { g_taskFullSync = true; return; }
    {
        std::lock_guard<std::mutex> parseLock(g_parseMutex);
        g_stream.clear(); g_stream.reserve(count + 64u);
        for (size_t at = 0; at + 1u < count;) {
            const uint32_t op = (words[at] >> 24) & 0x3Fu;
            if (op >= 0x08u && op <= 0x0Fu) {
                const uint32_t size = rdpTriangleWords(op);
                if (at + size > count) break;
                g_stream.push_back((words[at] & 0x00FFFFFFu) | (op << 24));
                g_stream.insert(g_stream.end(), words + at + 1, words + at + size);
                at += size;
            } else if (op == 0x24u || op == 0x25u) {
                if (at + 4u > count) break;
                const uint32_t rect[6] = { (words[at] & 0x00FFFFFFu) | ((0xC0u | op) << 24), words[at + 1], 0xE1000000u, words[at + 2], 0xF1000000u, words[at + 3] };
                g_stream.insert(g_stream.end(), rect, rect + 6);
                at += 4u;
            } else {
                g_stream.push_back((words[at] & 0x00FFFFFFu) | ((op ? (0xC0u | op) : 0u) << 24));
                // Las direcciones del RDP son fisicas: sin segmentos
                g_stream.push_back(op >= 0x3Du ? (0x80000000u | (words[at + 1] & 0x007FFFFFu)) : words[at + 1]);
                at += 2u;
            }
        }
        g_stream.insert(g_stream.end(), 6u, 0u);
    }
    rcp_hle_submit_task(rdram, 0x00800000u);
    std::lock_guard<std::mutex> parseLock(g_parseMutex);
    g_stream.clear();
}

// Dibujo por partes sobre la misma pantalla (Pokemon Stadium al elegir equipo): pinta el fondo unos cuadros y despues solo
// lo que cambia; en la consola lo demas sigue en el framebuffer. Se anota a que imagen la ha cubierto entera un cuadro
struct CoveredImage { uint32_t image = 0, bytes = 0; uint64_t sample = 0; };
static CoveredImage g_covered[4];  // protegidos por g_parseMutex

// Una palabra de cada 256 bytes: basta para ver que la CPU ha borrado o repintado el framebuffer
static uint64_t sampleRdram(const uint8_t* r, uint32_t at, uint32_t bytes) {
    uint64_t h = 1469598103934665603ull;
    for (uint32_t i = 0; i + 8u <= bytes; i += 256u) { uint64_t word; std::memcpy(&word, r + at + i, 8); h = (h ^ word) * 1099511628211ull; }
    return h;
}

// true = la tarea solo anade 2D a una imagen ya cubierta entera: la superficie conserva lo anterior
static bool addsToCoveredImage(const FrameBuild& f, const uint8_t* r) {
    if (g_drawImage == 0 || g_drawImage == g_depthImg) return false;
    // Lo que tapan los rectangulos opacos, en una rejilla de 32 x 24: los fondos suelen ir en tiras o baldosas
    uint32_t cells[24] = {};
    bool flat = true;
    for (const DrawBatch& b : f.batches) {
        if (b.st.zClear || b.st.zMask) continue;
        const float sx0 = b.st.scissor.x0 / 65535.f * 2.f - 1.f, sx1 = b.st.scissor.x1 / 65535.f * 2.f - 1.f;
        const float sy0 = 1.f - b.st.scissor.y1 / 65535.f * 2.f, sy1 = 1.f - b.st.scissor.y0 / 65535.f * 2.f;
        for (GLint i = b.first; i + 2 < b.first + b.count; i += 3) {
            const GlVertex* v = &f.verts[(size_t)i];
            if (v[0].w != 1.f || v[1].w != 1.f || v[2].w != 1.f) { flat = false; continue; }
            if (b.st.blend) continue;
            const float left = std::max(sx0, std::min({ v[0].x, v[1].x, v[2].x })), right = std::min(sx1, std::max({ v[0].x, v[1].x, v[2].x }));
            const float bottom = std::max(sy0, std::min({ v[0].y, v[1].y, v[2].y })), top = std::min(sy1, std::max({ v[0].y, v[1].y, v[2].y }));
            // Celdas cuyo centro queda dentro
            const int c0 = std::max(0, (int)std::ceil((left + 1.f) * 16.f - 0.5f)), c1 = std::min(31, (int)std::floor((right + 1.f) * 16.f - 0.5f));
            const int r0 = std::max(0, (int)std::ceil((bottom + 1.f) * 12.f - 0.5f)), r1 = std::min(23, (int)std::floor((top + 1.f) * 12.f - 0.5f));
            if (c0 > c1) continue;
            const uint32_t mask = (0xFFFFFFFFu >> (31 - (c1 - c0))) << c0;
            for (int row = r0; row <= r1; ++row) cells[row] |= mask;
        }
    }
    bool covers = true;
    for (uint32_t row : cells) covers = covers && row == 0xFFFFFFFFu;
    CoveredImage* slot = nullptr;
    for (CoveredImage& c : g_covered) if (c.image == g_drawImage) slot = &c;
    if (covers) {
        static uint32_t s_next = 0;
        if (!slot) slot = &g_covered[s_next++ & 3u];
        const uint64_t bytes = (uint64_t)g_screenWidth.load() * (uint32_t)g_screenH * 2u;
        if (g_drawImage + bytes > 0x00800000u) { *slot = {}; return false; }
        *slot = { g_drawImage, (uint32_t)bytes, sampleRdram(r, g_drawImage, (uint32_t)bytes) };
        return false;
    }
    if (!flat || !slot || !shownImage(g_drawImage)) return false;
    if (sampleRdram(r, slot->image, slot->bytes) != slot->sample) { *slot = {}; return false; }
    return true;
}

extern "C" void rcp_hle_submit_task(const uint8_t* rdram, size_t rdramSize) {
    std::lock_guard<std::mutex> parseLock(g_parseMutex);
    const bool rdpList = g_rdpListAddr != 0, stream = !rdpList && !g_stream.empty();
    if (!rdram || !(rdramSize >= 0x00800000u) || (!rdpList && !stream && rcp_hle_read_dmem(0xFC0u) != 1u)) return;
    uint32_t rawDl = rdpList ? (0x80000000u | g_rdpListAddr) : rcp_hle_read_dmem(0xFF0u), dlAddr = rdpList ? g_rdpListAddr : resolveAddr(rawDl);
    if (stream) { rawDl = 0; dlAddr = 0; }
    else if (dlAddr == 0 || dlAddr + 8 >= 0x00800000u) return;
    const uint32_t streamBytes = stream ? (uint32_t)g_stream.size() * 4u : 0u;
    // El estado del RDP sigue de una tarea a otra: el microcodigo no lo repite
    struct { uint32_t color, depth; bool wide; Scissor scissor; PixelScissor pixels; } kept = { g_colorImg, g_depthImg, g_color32, g_scissor, g_scissorPx };
    PerfScope perfSubmit(g_perfSubmitNs); if (!rdpList) ++g_perfTasks;
    if (!rdpList) g_taskFullSync = true;
    const Ucode ucode = rdpList || stream ? g_lastUcode : detectUcode(rdram, resolveAddr(rcp_hle_read_dmem(0xFD8u)), rcp_hle_read_dmem(0xFDCu));
    if (!rdpList) g_lastUcode = ucode;
    bool f2 = ucode == UCODE_F3DEX2, ex = ucode == UCODE_F3DEX;
    g_dkr = (ucode == UCODE_FAST3D && !rdpList && !stream) ? dkrMicrocode(rdram, rcp_hle_read_dmem(0xFD0u)) : 0;
    g_pdVtx = g_dkr == 3;
    if (g_pdVtx) g_dkr = 0;
    g_dkrMtxBase = g_dkrVtxBase = g_dkrNext = 0; g_dkrBillboard = false;
    // F3DEX2 2.08 retocado de Cruis'n Exotica: G_SPECIAL_1 (0xD5) ejecuta N ordenes de otra direccion y vuelve, sin
    // G_ENDDL. Ahi van todas sus cargas de textura: sin ella, todo salia con la misma textura
    const bool countCalls = f2 && !rdpList && !stream && microcodeCrc(rdram, rcp_hle_read_dmem(0xFD0u)) == 0xC6121CAAu;
    // Fast3D preliminar de Wave Race 64 y Shadows of the Empire: G_VTX lleva (n << 9 | 16n - 1) y los indices van x5.
    // Se reconoce por esa longitud: en el Fast3D normal es multiplo de 16
    bool beta = false;
    // La copia de los otros modos que guarda el RSP si empieza de cero en cada tarea (el microcodigo se vuelve a cargar):
    // G_SETOTHERMODE_L/H cambia un campo de ella y la manda entera al RDP
    uint32_t rspL = 0, rspH = OTHERH_DEFAULT;
    setIdentity(g_projMtx); setIdentity(g_mvStack[0]); g_mvTop = 0; updateMvp();
    // El combinador, los otros modos y los colores primitivo y de entorno son registros del RDP: se conservan entre tareas
    // (Quake II pone el de entorno a negro una sola vez al arrancar; devolverlo a blanco en cada tarea dejaba a sus enemigos
    // como siluetas blancas. Quake 64 escribe texto en una tarea que no pone ni combinador ni modos: salia como cajas lisas)
    g_texTile = 0; g_texLevel = 0; g_texDirty = true; g_curTex = 0;
    g_objMtx = {}; std::memset(g_objStatus, 0, sizeof(g_objStatus));  // van en la DMEM, que se carga de nuevo
    ++g_parseFrame;
    g_taskRdram = rdram;
    touchRenderedTextures();
    trimTextureCache();
    g_f3dex2 = f2; g_geomMode = 0; g_texOn = false; g_texScaleS = g_texScaleT = 1.f;
    g_numDirLights = 1; g_colorImg = g_depthImg = 0; g_color32 = g_color16 = g_color8 = false; g_offFill.pending = false; g_stats = {};
    g_drawImage = g_paintImage = 0;
    if (!rdpList) { g_lastScreenTris = g_screenTris; g_screenTris = false; }
    g_scissor = SCISSOR_FULL; g_scissorPx = {}; g_viewport = VIEWPORT_FULL; g_rdpHalf1 = 0;
    g_clipRatio = f2 ? 2.f : 1.f;  // la de fabrica: F3DEX2 trae 2, los anteriores 1
    if (stream) {
        g_colorImg = kept.color; g_depthImg = kept.depth;
        g_color32 = kept.wide; g_scissor = kept.scissor; g_scissorPx = kept.pixels;
    }
    auto command = [&](uint32_t at) { return stream ? (at / 4u < g_stream.size() ? g_stream[at / 4u] : 0u) : rdBE32(rdram, at); };
    FrameBuild frame; frame.verts.reserve(8192);
    if (!rdpList && !g_listVerts.empty()) {  // el borrado que la CPU envio por el RDP antes de esta tarea
        frame.verts = std::move(g_listVerts); frame.batches = std::move(g_listBatches); g_listVerts.clear(); g_listBatches.clear();
    }
    g_imageFrom = frame.verts.size(); g_imageTris = 0; g_imageCovered = false;
    // Borrado por franjas de otro framebuffer despues de dibujar: [primer vertice, final), filas cubiertas
    uint32_t nextImage = 0; size_t nextFrom = 0, nextEnd = 0; float nextTop = 0.f, nextBottom = 0.f;
    uint32_t stk[18] = {0}; int sp = 0, steps = 0; uint32_t pc = dlAddr;
    bool sawFullSync = false, cleanEnd = false;
    uint32_t sentTri[44], sentWords = 0;  // triangulo del RDP que llega a trozos en G_RDPHALF_*
    int limit = rdpList ? (int)(g_rdpListBytes / 8u) : -1, stkLimit[18] = {0};  // ordenes que quedan de una lista llamada por longitud (G_DMA_DL de Rare)
    while (!(pc + 8 > 0x00800000u) && !(steps++ >= 32768 && !stream)) {
        if (stream && pc + 8u > streamBytes) { cleanEnd = true; break; }
        if (limit == 0) { if (sp > 0) { pc = stk[--sp]; limit = stkLimit[sp]; continue; } cleanEnd = true; break; }
        if (limit > 0) --limit;
        uint32_t w0 = command(pc), w1 = command(pc+4); pc += 8; uint8_t op = (uint8_t)(w0 >> 24);
#ifdef N64_WINDOWS
        {   // depuracion: que comandos grafico envia el juego (histograma de codigos, cada 400 tareas)
            static uint32_t s_hist[256]; static uint32_t s_tasks = 0, s_lastTask = ~0u;
            ++s_hist[op];
            if (s_lastTask != g_perfTasks) {
                s_lastTask = g_perfTasks;
                if (++s_tasks % 400 == 0) {
                    char line[1500]; int n = 0;
                    for (int c = 0; c < 256 && n < 1400; ++c) if (s_hist[c]) n += std::snprintf(line + n, sizeof(line) - n, " %02X:%u", c, s_hist[c]);
                    RCP_LOGI("OPCODES (ucode %s):%s", f2 ? "F3DEX2" : ex ? "F3DEX" : "Fast3D", line);
                }
            }
        }
#endif
        if (op == 0xE9u) sawFullSync = true;  // G_RDPFULLSYNC
        if (stream) {
            if (op >= 0x08u && op <= 0x0Fu) { rdpTriangle(frame, g_stream.data() + (pc - 8u) / 4u); pc += rdpTriangleWords(op) * 4u - 8u; continue; }
        } else if ((f2 && op == 0xDDu) || (ex && op == 0xAFu)) {  // G_LOAD_UCODE: cambia de microcodigo a mitad de la lista (S2DEX <-> F3DEX)
            Ucode next = detectUcode(rdram, resolveAddr(g_rdpHalf1), (w0 & 0xFFFFu) + 1u);
            // Uno sin nombre conocido no puede dejar la lista como Fast3D: ya no se seguirian ni sus G_DL ni la vuelta atras
            if (next == UCODE_FAST3D) next = f2 ? UCODE_F3DEX2 : UCODE_F3DEX;
            f2 = next == UCODE_F3DEX2; ex = next == UCODE_F3DEX; g_f3dex2 = f2;
            g_clipRatio = f2 ? 2.f : 1.f;
        } else if (g_s2dex && !rdpList && (f2 || ex) && objectOpcode(f2, w0)) {  // objetos 2D de S2DEX
            const uint32_t object = objectOpcode(f2, w0);
            if (object != 0x04u) objectCommand(frame, rdram, object, w0, resolveAddr(w1));
            else {  // G_SELECT_DL: llama a la lista (que carga una textura) solo si el estado no dice que ya esta
                uint32_t& status = g_objStatus[(g_objHalf[0] >> 18) & 3u];
                const uint32_t flag = g_objHalf[1], mask = w1;
                if ((status & mask) != flag) {
                    status = (status & ~mask) | (flag & mask);
                    const uint32_t t = resolveAddr((w0 << 16) | (g_objHalf[0] & 0xFFFFu));
                    if (t > 0 && t < 0x00800000u) {
                        if (((w0 >> 16) & 0xFFu) == 0 && sp < 18) { stkLimit[sp] = limit; limit = -1; stk[sp++] = pc; }
                        pc = t;
                    }
                }
            }
        } else if (g_s2dex && !rdpList && ex && op == 0xBCu && (w0 & 0xFFu) == 8u) {  // G_MW_GENSTAT (en F3DEX seria la niebla)
            g_objStatus[(w0 >> 10) & 3u] = w1;
        } else if (g_s2dex && f2 && op == 0xDBu && ((w0 >> 16) & 0xFFu) == 8u) {
            g_objStatus[(w0 >> 2) & 3u] = w1;
        } else if (f2 && g_cbfd && op >= 0x10u && op <= 0x1Fu) {  // cuatro triangulos con indices de 5 bits
            pushTri(frame, (w0>>23)&31u, (w0>>18)&31u, (((w0>>15)&7u)<<2) | ((w1>>30)&3u));
            pushTri(frame, (w0>>10)&31u, (w0>>5)&31u, w0&31u);
            pushTri(frame, (w1>>25)&31u, (w1>>20)&31u, (w1>>15)&31u);
            pushTri(frame, (w1>>10)&31u, (w1>>5)&31u, w1&31u);
        } else if (f2 && g_cbfd && op == 0xDCu && (w0&0xFFu)==14u) {
            g_cbfdNormals = resolveAddr(w1);
        } else if (f2 && g_cbfd && op == 0xDCu && (w0&0xFFu)==10u) {  // luces de 48 bytes; las dos primeras, los ejes de reflejo
            const uint32_t a = resolveAddr(w1), slot = ((w0>>8)&0xFFu) / 6u;
            cbfdLightMem(rdram, w0, a);
            if (slot < 2u) loadVector(rdram, a, g_lookat[slot]);
        } else if (f2 && g_cbfd && op == 0xDBu && ((w0>>16)&0xFFu)==2u) {  // G_MW_NUMLIGHT
            g_cbfdLights = std::min(w1 / 48u, 11u);
        } else if (f2 && g_cbfd && op == 0xDBu && ((w0>>16)&0xFFu)==0x10u) {  // escala y desplazamiento de las posiciones
            const uint32_t at = w0 & 0xFFFFu;
            if (at + 4u <= sizeof(g_cbfdCoord)) for (uint32_t i = 0; i < 4u; ++i) g_cbfdCoord[at + i] = (uint8_t)(w1 >> (24u - 8u * i));
        } else if (f2) {
            if (op == 0xDFu) { if (sp > 0) { pc = stk[--sp]; limit = stkLimit[sp]; continue; } cleanEnd = true; break; }
            else if (op == 0xDEu) { uint32_t t = resolveAddr(w1); bool call = ((w0>>16)&0xFFu)==0; if (!(t>0&&!(t>=0x00800000u))) { if (call) continue; break; } if (call && !(sp>=18)) { stkLimit[sp] = limit; limit = -1; stk[sp++]=pc; } pc=t; }
            else if (op == 0xD5u && countCalls) {  // la direccion es fisica, sin segmentos
                const uint32_t t = w1 & 0x00FFFFFFu, count = w0 & 0x00FFFFFFu;
                if (t != 0 && count != 0 && count <= 0x1000u && t + count * 8u <= 0x00800000u && sp < 18) {
                    // Dentro de otra lista por longitud no se apila: el microcodigo solo guarda una vuelta
                    if (limit < 0) { stkLimit[sp] = limit; stk[sp++] = pc; }
                    pc = t; limit = (int)count;
                }
            }
            else if (op == 0xDBu && ((w0>>16)&0xFFu)==6) { uint32_t s=(w0&0xFFFFu)/4u; if (!(s>=16)) g_segments[s]=w1&0x00FFFFFFu; }
            else if (op == 0xD6u && g_flx) flxDma(rdram, w0, resolveAddr(w1));  // G_DMA_IO
            else if (op == 0xDAu) applyMatrixCmd(rdram, resolveAddr(w1), (uint8_t)(w0&0xFFu), true);
            else if (op == 0xD8u) { g_mvTop = std::max(0, g_mvTop - (int)(w1/64u)); updateMvp(); }
            else if (op == 0x01u) { uint32_t n=(w0>>12)&0xFFu; loadVertices(rdram, resolveAddr(w1), ((w0&0xFFu)/2u)-n, n); }
            else if (op == 0x05u) pushTri(frame, ((w0>>16)&0xFFu)/2, ((w0>>8)&0xFFu)/2, (w0&0xFFu)/2);
            else if (op == 0x06u) { pushTri(frame, ((w0>>16)&0xFFu)/2, ((w0>>8)&0xFFu)/2, (w0&0xFFu)/2); pushTri(frame, ((w1>>16)&0xFFu)/2, ((w1>>8)&0xFFu)/2, (w1&0xFFu)/2); }
            else if (op == 0x07u) { pushTri(frame, ((w0>>16)&0xFFu)/2, ((w0>>8)&0xFFu)/2, (w0&0xFFu)/2); pushTri(frame, ((w1>>16)&0xFFu)/2, ((w1>>8)&0xFFu)/2, (w1&0xFFu)/2); }  // G_QUAD
            else if (op == 0x02u) modifyVertex((w0>>16)&0xFFu, (w0&0xFFFFu)/2u, w1);   // G_MODIFYVTX
            else if (op == 0xE1u) g_rdpHalf1 = w1;
            else if (op == 0x04u) { const uint32_t t = resolveAddr(g_rdpHalf1); if (t > 0) pc = t; }  // G_BRANCH_Z: detalle cercano
            else if (op == 0xDCu && (w0&0xFFu)==8u) loadViewport(rdram, resolveAddr(w1));
            else if (op == 0xDCu && (w0&0xFFu)==14u) {  // G_FORCEMTX: la matriz ya combinada llega entera (motor AKI)
                const uint32_t at = resolveAddr(w1); if (at != 0 && at + 64 <= 0x00800000u) { loadN64Matrix(rdram, at, g_mvp); g_stats.mtx++; } }
            else if (op == 0xD9u) g_geomMode = (g_geomMode & (w0 & 0x00FFFFFFu)) | w1;
            else if (op == 0xD7u) { g_texOn = ((w0>>1)&0x7Fu) != 0; g_texTile = (w0>>8)&7u; g_texLevel = (w0>>11)&7u; g_texDirty = true; const float one = g_fam ? 32768.f : 65536.f; g_texScaleS = (w1>>16)/one; g_texScaleT = (w1&0xFFFFu)/one; }
            else if (op == 0xE2u) { uint32_t len = (w0&0xFFu)+1u; int sft = 32 - (int)((w0>>8)&0xFFu) - (int)len;  // G_SETOTHERMODE_L
                if (sft >= 0 && len <= 32u) { uint32_t m = len == 32u ? 0xFFFFFFFFu : ((1u<<len)-1u) << sft; g_otherL = rspL = (rspL & ~m) | (w1 & m); } }
            else if (op == 0xE3u) { uint32_t len = (w0&0xFFu)+1u; int sft = 32 - (int)((w0>>8)&0xFFu) - (int)len;  // G_SETOTHERMODE_H
                if (sft >= 0 && len <= 32u) { uint32_t m = len == 32u ? 0xFFFFFFFFu : ((1u<<len)-1u) << sft; g_otherH = rspH = (rspH & ~m) | (w1 & m); g_texDirty = true; } }
            else if (op == 0xDCu && (w0&0xFFu)==10u) { int idx = (int)(((w0>>8)&0xFFu)*8u) / 24;  // G_MV_LIGHT: 0,1 = ejes de reflejo
                if (idx >= 2) loadLight(rdram, resolveAddr(w1), idx - 2); else loadVector(rdram, resolveAddr(w1), g_lookat[idx]); }
            else if (op == 0xDBu && ((w0>>16)&0xFFu)==10u) setLightColor((w0&0xFFFFu), 24u, w1);  // G_MW_LIGHTCOL
            else if (op == 0xDBu && ((w0>>16)&0xFFu)==4u && (w0&0xFFFFu)==4u) g_clipRatio = (float)std::max(1u, std::min(w1, 6u));  // G_MW_CLIP
            else if (op == 0xDBu && ((w0>>16)&0xFFu)==2u) g_numDirLights = std::min((int)(w1/24u), 7);
            else if (op == 0xDBu && ((w0>>16)&0xFFu)==8u && (w0&0xFFFFu)==0u) { g_fogMul = (int16_t)(w1 >> 16); g_fogOffset = (int16_t)(w1 & 0xFFFFu); }  // G_MW_FOG
            // Sigue a G_TEXTURE (que trae T = 0). Tomado como niebla, el escenario quedaba a franjas y tapado de blanco
            else if (op == 0xDBu && g_fam && (w0&0x00FFFFFFu)==0x080010u) g_texScaleT = (w1&0xFFFFu)/32768.f;
        } else if (g_dkr && (op == 0x01u || op == 0x02u || op == 0x04u || op == 0x05u || op == 0x07u || op == 0xBFu ||
                             (op == 0xBCu && ((w0 & 0xFFu) == 2u || (w0 & 0xFFu) == 10u)))) {
            if (op == 0x01u) dkrMatrix(rdram, w0, w1);
            else if (op == 0x04u) dkrVertices(rdram, w0, w1);
            else if (op == 0x05u) dkrTriangles(frame, rdram, w0, w1);
            else if (op == 0x07u) {
                const uint32_t t = resolveAddr(w1);
                if (t != 0 && sp < 18) { stkLimit[sp] = limit; stk[sp++] = pc; pc = t; limit = (int)((w0 >> 16) & 0xFFu); }
            }
            else if (op == 0xBFu) { g_dkrMtxBase = w0 & 0x00FFFFFFu; g_dkrVtxBase = w1 & 0x00FFFFFFu; }
            else if (op == 0xBCu && (w0 & 0xFFu) == 2u) g_dkrBillboard = (w1 & 1u) != 0;
            else if (op == 0xBCu) { g_mvTop = (int)((w1 >> 6) & 3u); updateMvp(); }
        } else {
            if (op == 0xB8u) { if (sp > 0) { pc = stk[--sp]; limit = stkLimit[sp]; continue; } cleanEnd = true; break; }
            else if (op == 0x06u) { uint32_t t = resolveAddr(w1); bool call = ((w0>>16)&0xFFu)==0; if (!(t>0&&!(t>=0x00800000u))) { if (call) continue; break; } if (call && !(sp>=18)) { stkLimit[sp] = limit; limit = -1; stk[sp++]=pc; } pc=t; }
            else if (op == 0xBCu && (w0&0xFFu)==6) { uint32_t s=((w0>>8)&0xFFFFu)/4u; if (!(s>=16)) g_segments[s]=w1&0x00FFFFFFu; }
            else if (op == 0x01u) applyMatrixCmd(rdram, resolveAddr(w1), (uint8_t)((w0>>16)&0xFFu), false);
            else if (op == 0xBDu) { if (g_mvTop > 0) { g_mvTop--; updateMvp(); } }
            else if (op == 0x09u) {  // G_SPRITE2D_BASE; le siguen SCALEFLIP (0xBE) y DRAW (0xBD), que ahi no son CULLDL ni POPMTX
                const uint32_t sprite = resolveAddr(w1);
                float scaleX = 1.f, scaleY = 1.f;
                bool flipX = false, flipY = false;
                g_isRect = true;
                while (pc + 8 <= 0x00800000u) {
                    const uint32_t c0 = command(pc), c1 = command(pc + 4);
                    if ((c0 >> 24) == 0xBEu) {
                        flipX = ((c0 >> 8) & 0xFFu) != 0; flipY = (c0 & 0xFFu) != 0;
                        scaleX = (c1 >> 16) / 1024.f; scaleY = (c1 & 0xFFFFu) / 1024.f;
                    } else if ((c0 >> 24) == 0xBDu) {
                        drawSprite2D(frame, rdram, sprite, scaleX, scaleY, flipX, flipY, (int16_t)(c1 >> 16) / 4.f, (int16_t)(c1 & 0xFFFFu) / 4.f);
                    } else break;
                    pc += 8;
                }
                g_isRect = false;
            }
            else if (op == 0x04u && g_pdVtx) loadVertices(rdram, resolveAddr(w1), (w0>>16)&0x0Fu, ((w0>>20)&0x0Fu)+1u);
            else if (op == 0x04u && !ex) {
                const uint32_t count = (w0>>9)&0x7Fu;
                if (count && (w0 & 0x1FFu) == count * 16u - 1u) beta = true;
                if (beta) loadVertices(rdram, resolveAddr(w1), ((w0>>16)&0xFFu)/5u, count);
                else loadVertices(rdram, resolveAddr(w1), (w0>>16)&0x0Fu, ((w0>>20)&0x0Fu)+1u);
            }
            else if (op == 0x04u) loadVertices(rdram, resolveAddr(w1), ((w0>>16)&0xFFu)/2u, (w0>>10)&0x3Fu);
            else if (op == 0x07u && g_pdVtx) g_pdColorBase = resolveAddr(w1);
            else if (op == 0xBFu) { const int d = ex ? 2 : beta ? 5 : 10; pushTri(frame, ((w1>>16)&0xFFu)/d, ((w1>>8)&0xFFu)/d, (w1&0xFFu)/d); }
            else if (op == 0xB5u && !g_lineUcode) {  // G_QUAD (con F3DEX 0.95, el logotipo entero de Mario Kart 64)
                const int d = ex ? 2 : beta ? 5 : 10;
                const int a = (int)(w1>>24)/d, b = (int)((w1>>16)&0xFFu)/d, c = (int)((w1>>8)&0xFFu)/d, e = (int)(w1&0xFFu)/d;
                pushTri(frame, a, b, c); pushTri(frame, a, c, e);
            }
            else if (op == 0xB1u && beta) {  // G_TRI2 preliminar
                pushTri(frame, ((w0>>16)&0xFFu)/5, ((w0>>8)&0xFFu)/5, (w0&0xFFu)/5);
                pushTri(frame, ((w1>>16)&0xFFu)/5, ((w1>>8)&0xFFu)/5, (w1&0xFFu)/5);
            }
            else if (op == 0xB1u && ex) {  // G_TRI2
                pushTri(frame, ((w0>>16)&0xFFu)/2, ((w0>>8)&0xFFu)/2, (w0&0xFFu)/2);
                pushTri(frame, ((w1>>16)&0xFFu)/2, ((w1>>8)&0xFFu)/2, (w1&0xFFu)/2);
            }
            else if (op == 0xB1u) {  // G_TRI4 (la variante de Fast3D de GoldenEye; Fast3D estandar no usa 0xB1)
                // Cuatro triangulos con indices de 4 bits: x e y en w1, z en la mitad baja de w0. Los huecos van a cero
                for (uint32_t k = 0; k < 4; ++k) {
                    const uint32_t x = (w1 >> (8u * k)) & 0xFu, y = (w1 >> (8u * k + 4u)) & 0xFu, z = (w0 >> (4u * k)) & 0xFu;
                    if (x != y || y != z) pushTri(frame, x, y, z);
                }
            }
            else if (op == 0xB2u && ex) modifyVertex((w0>>16)&0xFFu, (w0&0xFFFFu)/2u, w1);   // G_MODIFYVTX
            else if (op == 0xB4u) g_rdpHalf1 = w1;
            // Fast3D pasa al RDP lo que llega en G_RDPHALF_1 + G_RDPHALF_CONT/2 (cada par, una palabra de 64 bits). GoldenEye
            // pinta asi el cielo y el agua: triangulos del RDP que monta la CPU (0xC8-0xCF). Sin esto el cielo salia negro
            else if ((op == 0xB2u || op == 0xB3u) && !ex && (sentWords != 0 || (g_rdpHalf1 >> 27) == 0x19u)) {
                sentTri[sentWords++] = g_rdpHalf1; sentTri[sentWords++] = w1;
                if (sentWords >= rdpTriangleWords((sentTri[0] >> 24) & 0x3Fu)) {
                    const int tile = g_texTile; const bool on = g_texOn; const uint32_t level = g_texLevel;
                    rdpTriangle(frame, sentTri); sentWords = 0;
                    // La tesela del triangulo del RDP no cambia la de G_TEXTURE, que es del RSP
                    if (tile != g_texTile || on != g_texOn || level != g_texLevel) { g_texTile = tile; g_texOn = on; g_texLevel = level; g_texDirty = true; }
                }
            }
            else if (op == 0xB0u && ex) { const uint32_t t = resolveAddr(g_rdpHalf1); if (t > 0) pc = t; }  // G_BRANCH_Z
            else if (op == 0x03u && ((w0>>16)&0xFFu) == 0x80u) loadViewport(rdram, resolveAddr(w1));
            // gSPForceMatrix: la matriz ya combinada llega en cuatro trozos de 16 bytes seguidos (G_MV_MATRIX_1..4 = 0x9E,
            // 0x98, 0x9A, 0x9C); con el ultimo esta entera. Sin ella (Donald Duck Goin' Quackers) los personajes y muebles
            // usaban la matriz anterior y salian como poligonos lisos enormes que tapaban la escena
            else if (op == 0x03u && ((w0>>16)&0xFFu) == 0x9Cu) {
                const uint32_t last = resolveAddr(w1); if (last > 48u && last + 16u <= 0x00800000u) { loadN64Matrix(rdram, last - 48u, g_mvp); g_stats.mtx++; } }
            else if (op == 0xB7u) g_geomMode |= w1;    // G_SETGEOMETRYMODE
            else if (op == 0xB6u) g_geomMode &= ~w1;   // G_CLEARGEOMETRYMODE
            else if (op == 0xBBu) { g_texOn = (w0&0xFFu) != 0; g_texTile = (w0>>8)&7u; g_texLevel = (w0>>11)&7u; g_texDirty = true; g_texScaleS = (w1>>16)/65536.f; g_texScaleT = (w1&0xFFFFu)/65536.f; }  // G_TEXTURE
            else if (op == 0xB9u) { uint32_t sft = (w0>>8)&0xFFu, len = w0&0xFFu;  // G_SETOTHERMODE_L (render mode)
                if (sft < 32u && len > 0u && !(len > 32u)) { uint32_t m = (len >= 32u ? 0xFFFFFFFFu : ((1u<<len)-1u)) << sft; g_otherL = rspL = (rspL & ~m) | (w1 & m); } }
            else if (op == 0x03u) { uint32_t idx = (w0>>16)&0xFFu;  // G_MOVEMEM: G_MV_LOOKATY/X y G_MV_Ln
                if (idx>=0x86u && !(idx>0x94u)) loadLight(rdram, resolveAddr(w1), (int)(idx-0x86u)/2);
                else if (idx == 0x84u || idx == 0x82u) loadVector(rdram, resolveAddr(w1), g_lookat[idx == 0x84u ? 0 : 1]); }
            else if (op == 0xBAu) { uint32_t sft = (w0>>8)&0xFFu, len = w0&0xFFu;  // G_SETOTHERMODE_H
                if (sft < 32u && len > 0u && !(len > 32u)) { uint32_t m = (len >= 32u ? 0xFFFFFFFFu : ((1u<<len)-1u)) << sft; g_otherH = rspH = (rspH & ~m) | (w1 & m); g_texDirty = true; } }
            else if (op == 0xBCu && (w0&0xFFu)==4u && ((w0>>8)&0xFFFFu)==4u) g_clipRatio = (float)std::max(1u, std::min(w1, 6u));  // G_MW_CLIP
            else if (op == 0xBCu && (w0&0xFFu)==10u) setLightColor((w0>>8)&0xFFFFu, 32u, w1);  // G_MW_LIGHTCOL
            else if (op == 0xBCu && (w0&0xFFu)==8u) { g_fogMul = (int16_t)(w1 >> 16); g_fogOffset = (int16_t)(w1 & 0xFFFFu); }  // G_MW_FOG
            else if (op == 0xBCu && (w0&0xFFu)==2u) g_numDirLights = std::max(0, std::min((int)((w1 - 0x80000000u)/32u) - 1, 7));  // G_MW_NUMLIGHT
        }
        if (op == 0xE4u && g_s2dex) { g_objHalf[0] = w0; g_objHalf[1] = w1; }  // en S2DEX es tambien G_RDPHALF_0
        if (op == 0xEEu) g_primDepth = w1;   // G_SETPRIMDEPTH
        if (op == 0xF9u) g_blendColor = w1;  // G_SETBLENDCOLOR (Banjo-Kazooie: siempre 0,0,0 con alfa 0x80, el umbral del alfa)
        if (op == 0xFAu) { g_primColor = w1; g_primLod = (uint8_t)(w0 & 0xFFu); }  // G_SETPRIMCOLOR (RGBA, LOD)
        else if (op == 0xF8u) g_fogColor = w1;                    // G_SETFOGCOLOR
        else if (op == 0xFBu) g_envColor = w1;                    // G_SETENVCOLOR
        else if (op == 0xEBu) {                                    // G_SETKEYR: centro y escala del rojo
            g_keyScale = (g_keyScale & 0x00FFFFFFu) | (w1 << 24); g_keyCenter = (g_keyCenter & 0x00FFFFFFu) | ((w1 & 0xFF00u) << 16); }
        else if (op == 0xEAu) {                                    // G_SETKEYGB: centro y escala de verde y azul
            g_keyScale = (g_keyScale & 0xFF000000u) | (w1 & 0x00FF0000u) | ((w1 & 0xFFu) << 8);
            g_keyCenter = (g_keyCenter & 0xFF000000u) | ((w1 >> 8) & 0x00FF0000u) | (w1 & 0xFF00u); }
        else if (op == 0xECu) g_convert = w1;                     // G_SETCONVERT (K0..K3, de YUV, no se usan)
        else if (op == 0xFCu) { g_cc0 = w0 & 0x00FFFFFFu; g_cc1 = w1; g_texDirty = true; }  // G_SETCOMBINE
        else if (op == 0xEFu) { g_otherH = rspH = w0 & 0x00FFFFFFu; g_otherL = rspL = w1; g_texDirty = true; }  // G_RDPSETOTHERMODE
        else if (op == 0xE4u || op == 0xE5u) {                    // G_TEXRECT / G_TEXRECTFLIP
            g_isRect = true;                                        // rastreador para rectangulos 2D con textura (textos/dialogos)
            // S,T y DsDx,DtDy llegan en los dos comandos siguientes (G_RDPHALF_*: su codigo cambia segun el microcodigo)
            auto isHalf = [](uint32_t c) { return c == 0xB4u || c == 0xB3u || c == 0xB2u || c == 0xE1u || c == 0xF1u; };
            if (pc + 16 <= 0x00800000u && isHalf(command(pc) >> 24) && isHalf(command(pc + 8) >> 24)) {
                const bool readback = screenReadback((int)((w1 >> 24) & 7u));
                if (readback && op == 0xE4u) noteScreenCopy(frame, w0, w1, command(pc + 4));
                if (readback && g_colorImg != g_depthImg && !g_screenTris && !g_lastScreenTris) g_mirrorScreen = true;
                // Copiar a la imagen de profundidad (el Z guardado de un decorado) no pinta nada en pantalla
                const bool toDepth = g_depthImg && g_colorImg == g_depthImg && !readback && !shownImage(g_colorImg);
                if (g_color8) indexedTexRect(rdram, w0, w1, command(pc + 4), command(pc + 12), op == 0xE5u);
                else if (!toDepth && !sideBuffer()
                         && !(op == 0xE4u && restoreTexRect(frame, w0, w1, command(pc + 4), command(pc + 12))) && !readback)
                    texRect(frame, w0, w1, command(pc + 4), command(pc + 12), op == 0xE5u);
                // Un rectangulo pequeno en la imagen Z es un lienzo auxiliar que luego se lee como textura (los destellos de
                // Mario Tennis, que mezclan ese lienzo con la pantalla): se escribe en la RDRAM, como hace el RDP. Los de las
                // repeticiones llegan a 176x147; con el limite en 128 se veia lo que hubiera antes en esa memoria
                const bool zScratch = toDepth && cycleType() < 2u
                    && ((w0 >> 14) & 0x3FFu) - ((w1 >> 14) & 0x3FFu) <= 256u && ((w0 >> 2) & 0x3FFu) - ((w1 >> 2) & 0x3FFu) <= 256u;
                if (offscreenImage() || readback || mirrorScreen() || zScratch) offscreenTexRect(rdram, w0, w1, command(pc + 4), command(pc + 12), op == 0xE5u);
                g_isRect = false;                                  // reset del rastreador despues de dibujar el rectangulo
                pc += 16;
            }
        }
        else if (op == 0xEDu) {                                   // G_SETSCISSOR
            const uint32_t right = ((w1 >> 12) & 0xFFFu) / 4u, bottom = (w1 & 0xFFFu) / 4u;
            if ((w0 & 0x00FFFFFFu) == 0u) { g_fullRight = right; g_fullBottom = bottom; }  // sigue puesto en el RDP
            // Conker recorta 2 columnas por cada lado de su imagen de 292x216 en los logotipos y el menu: la pantalla es la
            // linea entera. Sin esto se quedaban en 320x240 y la imagen salia encogida arriba a la izquierda
            const uint32_t left = ((w0 >> 12) & 0xFFFu) / 4u;
            customScreen(left > 0u && left <= 8u && right + left == g_colorWidth ? g_colorWidth : right, bottom, g_color8);
            setScissor(w0, w1);
        }
        else if (op == 0xFDu) { g_timgSiz = (w0>>19)&3u; g_timgWidth = (w0&0xFFFu)+1u; g_timgAddr = resolveAddr(w1); }  // G_SETTIMG
        else if (op == 0xF5u) setTile(w0, w1);                    // G_SETTILE
        else if (op == 0xF2u) setTileSize(w0, w1);                // G_SETTILESIZE
        else if (op == 0xF3u) loadBlock(rdram, w0, w1);           // G_LOADBLOCK
        else if (op == 0xF4u) loadTile(rdram, w0, w1);            // G_LOADTILE
        else if (op == 0xF0u) loadTlut(rdram, w0, w1);            // G_LOADTLUT
        else if (op == 0xF7u) { g_fillWord = w1; uint16_t c=(uint16_t)(w1&0xFFFFu); g_fillR=((c>>11)&0x1F)/31.f; g_fillG=((c>>6)&0x1F)/31.f; g_fillB=((c>>1)&0x1F)/31.f; }
        else if (op == 0xFFu) {  // G_SETCIMG: el ancho da la resolucion de los rectangulos (320x240 o 640x480)
            if (resolveAddr(w1) != g_colorImg) { keepRenderedImage(frame, rdram); g_imageFrom = frame.verts.size(); g_imageTris = 0; g_imageCovered = false; }
            g_colorImg = resolveAddr(w1);
            g_scratchClearDepth = true; g_texDirty = true;
            const uint32_t width = (w0 & 0xFFFu) + 1u;
            g_colorWidth = width;
            g_color32 = ((w0 >> 19) & 3u) == 3u;
            g_color16 = ((w0 >> 19) & 3u) == 2u;
            g_color8 = ((w0 >> 19) & 3u) == 1u;
            if (g_colorImg != g_lastDepthImg) g_lastColorImg = g_colorImg;
            if (g_colorImg != g_depthImg && (width == 320u || width == 640u)) {
                const bool onVi = width == g_screenWidth.load();
                const uint32_t height = width == 640u ? wideHeight(g_fullBottom) : width * 3u / 4u;
                const float oldW = g_screenW, oldH = g_screenH;
                g_screenH = (float)(onVi ? visibleRows(height) : height);
                g_screenW = (float)(onVi ? visibleColumns(width) : width);
                // El recorte puesto en esta tarea antes de la imagen esta en fracciones de la resolucion anterior (Vigilante 8
                // 2nd Offense pasa de 640 a 320 en la pantalla de carga y salia cortada por la mitad)
                if ((oldW != g_screenW || oldH != g_screenH) && g_scissorPx.x1 < 1024) setScissor(g_scissorW0, g_scissorW1);
            }
            // Rugrats: Scavenger Hunt (512x240) pone el recorte una sola vez, antes de la primera imagen, y el RDP lo
            // conserva. Sin mirarlo aqui la pantalla se quedaba en 320x240 y todo salia cortado por la derecha
            else if (g_colorImg != g_depthImg && width == g_screenWidth.load() && customScreen(g_fullRight, g_fullBottom, g_color8))
                setScissor(g_scissorW0, g_scissorW1);
        }
        else if (op == 0xFEu) g_lastDepthImg = g_depthImg = resolveAddr(w1);  // G_SETZIMG
        else if (op == 0xF6u) {
            // Un FILLRECT sobre el Z-buffer es el borrado de profundidad: lo hace glClear, no se dibuja
            if (g_depthImg != 0 && g_colorImg == g_depthImg) {
                g_stats.zClears++;
                // Uno pequeno y con otro color limpia un lienzo auxiliar (ver zScratch): Mario Tennis borra asi el de sus
                // destellos, y sin escribirlo quedaban debajo restos (recuadros azules o blancos sobre el jugador)
                const int x0 = std::max((int)((w1 >> 14) & 0x3FFu), g_scissorPx.x0), x1 = std::min((int)((w0 >> 14) & 0x3FFu), g_scissorPx.x1 - 1);
                const int y0 = std::max((int)((w1 >> 2) & 0x3FFu), g_scissorPx.y0), y1 = std::min((int)((w0 >> 2) & 0x3FFu), g_scissorPx.y1 - 1);
                if (cycleType() == 3u && g_color16 && g_fillWord != 0xFFFCFFFCu && x1 - x0 < 256 && y1 - y0 < 256)
                    for (int y = y0; y <= y1; ++y)
                        for (int x = x0; x <= x1; ++x)
                            writePixel16(const_cast<uint8_t*>(rdram), (uint32_t)x, (uint32_t)y, (uint16_t)((x & 1) ? g_fillWord : g_fillWord >> 16));
                else if (cycleType() == 3u && g_fillWord == 0xFFFCFFFCu && g_colorWidth == g_screenWidth.load() && x1 >= x0 && y1 >= y0)
                    pushDepthClear(frame, (float)x0, (float)y0, (float)x1 + 1.f, (float)y1 + 1.f);
                continue;
            }
            g_stats.rects++;
            float x1=((w0>>12)&0xFFFu)/4.f, y1=(w0&0xFFFu)/4.f; const float x0=((w1>>12)&0xFFFu)/4.f, y0=(w1&0xFFFu)/4.f;
            if (cycleType() == 3u && offscreenImage()) g_offFill = { g_colorImg, g_fillWord,
                std::max((int)x0, g_scissorPx.x0), std::max((int)y0, g_scissorPx.y0),
                std::min((int)x1, g_scissorPx.x1 - 1), std::min({ (int)y1, 1023, g_scissorPx.y1 - 1 }), true };
            if (g_color8) { indexedFill(rdram, x0, y0, x1, y1); continue; }
            if (coverageFetch()) { fillFullCoverage(rdram, x0, y0, x1, y1); continue; }
            if (sideBuffer()) continue;
            if (mirrorScreen()) mirrorFill(rdram, x0, y0, x1, y1);
            if (x0 <= 8.f && y0 <= 8.f && x1 >= (float)g_colorWidth - 9.f && y1 >= (float)g_scissorPx.y1 - 9.f) g_imageCovered = true;
            DrawState st{}; float r = g_fillR, g = g_fillG, b = g_fillB;
            if (g_color32) { r = (g_fillWord >> 24) / 255.f; g = ((g_fillWord >> 16) & 0xFFu) / 255.f; b = ((g_fillWord >> 8) & 0xFFu) / 255.f; }  // Quake II: sin esto, el negro salia azul
            if (cycleType() >= 2u) { x1 += 1.f; y1 += 1.f; st.cc0 = CC_SHADE0; st.cc1 = CC_SHADE1; }  // relleno: borde incluido
            else { st = rdpState(); r = g = b = 1.f; }  // en 1 o 2 ciclos pasa por el combinador (fundidos)
            float u = 0.f, v = 0.f;
            // Sin coordenadas propias, el RDP lee ahi el texel (0, 0) de la tesela 0. Pokemon Stadium 2 rellena asi los
            // bordes del marcador con la ultima letra cargada (transparente): con blanco salian lineas sueltas
            if (cycleType() < 2u && combinerUsesTexel(g_cc0, g_cc1, cycleType() == 1u ? 2 : 1)) {
                st.tex = resolveTexture(0, true);
                u = (0.5f - g_tiles[0].uls / 4.f) / g_texW; v = (0.5f - g_tiles[0].ult / 4.f) / g_texH;
                g_texDirty = true;
            }
            const uint32_t painted = g_paintImage;
            if (cycleType() >= 2u && painted != 0 && g_colorImg != painted && x0 <= 1.f && x1 >= g_screenW - 2.f) {
                if (nextImage != g_colorImg) { nextImage = g_colorImg; nextFrom = frame.verts.size(); nextTop = y0; nextBottom = y1; }
                nextTop = std::min(nextTop, y0); nextBottom = std::max(nextBottom, y1); nextEnd = frame.verts.size() + 6u;
            }
            const bool combined = cycleType() < 2u;
            pushRect(frame, st, x0, y0, x1, y1, [&](float x, float y) {
                GlVertex q = screenVertex(x, y, r, g, b, u, v);
                if (combined) noShade(q);
                return q;
            });
            if (cycleType() >= 2u) g_paintImage = painted;  // un relleno liso no cuenta como dibujo
        }
    }
    // Un borrado de la Z al final de la tarea no separa nada, y detras de el ya no se reconocia el borrado del
    // framebuffer siguiente (abajo)
    while (!rdpList && !frame.batches.empty() && frame.batches.back().st.zClear) {
        frame.verts.resize((size_t)frame.batches.back().first); frame.batches.pop_back();
    }
    keepRenderedImage(frame, rdram);
    if (!rdpList) g_taskFullSync = sawFullSync || !cleanEnd;
    if (rdpList) { g_listVerts = std::move(frame.verts); g_listBatches = std::move(frame.batches); return; }  // se dibuja con la tarea siguiente
    // La tarea termina borrando el framebuffer del cuadro siguiente (WCW-nWo Revenge): aqui solo hay una superficie y
    // ese borrado taparia el cuadro recien dibujado. La siguiente empieza en limpio de todos modos
    if (nextImage != 0 && nextImage != g_paintImage && nextEnd == frame.verts.size() && nextTop <= 1.f && nextBottom >= g_screenH - 2.f) {
        frame.verts.resize(nextFrom);
        while (!frame.batches.empty() && (size_t)frame.batches.back().first >= nextFrom) frame.batches.pop_back();
        if (!frame.batches.empty()) frame.batches.back().count = (GLsizei)(nextFrom - (size_t)frame.batches.back().first);
        g_drawImage = g_paintImage;
    }
    // Una tarea que solo borra: la pantalla entera, o casi (la zona visible dentro de un margen negro)
    bool wholeClear = frame.verts.size() == 6u, mostClear = false;
    if (wholeClear) {
        float left = 1.f, right = -1.f, bottom = 1.f, top = -1.f;
        for (const GlVertex& v : frame.verts) { left = std::min(left, v.x); right = std::max(right, v.x); bottom = std::min(bottom, v.y); top = std::max(top, v.y); }
        wholeClear = left < -0.97f && right > 0.97f && bottom < -0.97f && top > 0.97f;
        const bool flat = frame.batches.size() == 1u && !frame.batches[0].st.blend && frame.batches[0].st.cc0 == CC_SHADE0;  // no un fundido
        mostClear = flat && g_stats.rects == 1u && left < -0.8f && right > 0.8f && bottom < -0.8f && top > 0.8f;
    }
    // Dos tareas seguidas en la misma imagen sin que el VI cambie. El borrado cuenta como la primera de las dos (Shadows of
    // the Empire borra en una lista y dibuja en otra: publicadas por separado, la pantalla podia quedarse siempre en negro)
    if (!g_splitFrames && !g_memBackgrounds && (frame.verts.size() > 6u || wholeClear)) {
        static uint32_t s_image = 0, s_swaps = 0, s_hits = 0, s_since = 0;
        const uint32_t swaps = g_viSwaps.load();
        if (++s_since > 8u) s_hits = 0;  // una coincidencia suelta (pantalla de carga) no cuenta
        if (!wholeClear && g_drawImage != 0 && g_drawImage == s_image && swaps == s_swaps) {
            s_since = 0;
            if (++s_hits >= 4u) { g_splitFrames = true; RCP_LOGI("RCP: cuadros repartidos en varias tareas"); }
        }
        s_image = g_drawImage; s_swaps = swaps;
    }
    if (g_keepSurface.load()) g_splitFrames = true;
    MemoryFrame* over = nullptr;  // la tarea dibuja sobre un fondo de la RDRAM que aun no se ha presentado
    for (MemoryFrame& m : g_memFrames) if (m.pending && m.image == g_drawImage && m.verts.size() < 200000u) over = &m;
    if (over && over->pixels == 0u && ++over->tasks > (g_splitFrames ? 64u : 8u)) { over->pending = false; over = nullptr; }  // el VI no lo muestra
    // Borrar un framebuffer que el VI ha mostrado pero no esta mostrando no se ve todavia en la consola. Chameleon Twist 2
    // borra el del cuadro siguiente en una lista aparte: publicada, tapaba con negro el cuadro recien dibujado. Se guarda
    // hasta que el VI la muestre o llegue lo que se dibuja encima
    const uint32_t reading = g_viOrigin.load();
    const bool hidden = g_drawImage != 0 && shownImage(g_drawImage) && !(reading >= g_drawImage && reading - g_drawImage < 0x1000u);
    if (over && mostClear && over->pixels == 0u) { over->verts.clear(); over->batches.clear(); over->tasks = 0; }  // lo borra
    if (!over && ((wholeClear && g_memBackgrounds) || (mostClear && hidden))) over = claimMemoryFrame(g_drawImage, 0u);
    if (!over && g_splitFrames && g_drawImage != 0 && !frame.verts.empty()) over = claimMemoryFrame(g_drawImage, 0u);
    if (!frame.verts.empty() && over) {
        for (DrawBatch b : frame.batches) { b.first += (GLint)over->verts.size(); over->batches.push_back(b); }
        over->verts.insert(over->verts.end(), frame.verts.begin(), frame.verts.end());
    }
    else if (!frame.verts.empty()) {
        size_t nTris = frame.verts.size() / 3, nBatches = frame.batches.size();
        const bool retain = !rdpList && addsToCoveredImage(frame, rdram);
        {
            std::lock_guard<std::mutex> lk(g_triMutex);
            if (retain && g_takenSeq != g_submitSeq && g_submittedTris.size() < 200000u) {
                // La entrega anterior aun no se ha pintado: se suman, o se perderia lo que solo se dibuja una vez
                for (DrawBatch b : frame.batches) { b.first += (GLint)g_submittedTris.size(); g_submittedBatches.push_back(b); }
                g_submittedTris.insert(g_submittedTris.end(), frame.verts.begin(), frame.verts.end());
            } else {
                g_submittedTris = std::move(frame.verts); g_submittedBatches = std::move(frame.batches);
                g_submittedRetain = retain;
            }
            ++g_submitSeq;
        }
        g_frameCv.notify_one();
        // Lo que se acaba de entregar es el "cuadro anterior" de la tarea siguiente (ver ScreenLoad)
        g_lastFrame = {};
        const uint32_t width = g_screenWidth.load(), rows = (uint32_t)g_screenH;
        if (!g_splitFrames && !mirrorScreen() && g_drawImage && g_drawImage != g_depthImg && rows > 1u && shownImage(g_drawImage)
            && g_drawImage + (uint64_t)width * rows * 2u <= 0x00800000u) {
            g_lastFrame = { g_drawImage, rows, 0, 0, false, false };
            g_lastFrame.hash = gpuImageHash(rdram, g_lastFrame);
        }
        uint32_t dc = ++g_drawCalls;
        static size_t s_maxTris = 0; bool newMax = nTris > s_maxTris; if (newMax) s_maxTris = nTris;
        if (!(dc > 5) || (dc % 120 == 0) || newMax)
            RCP_LOGI("RCP Frame #%u (%s): dl=0x%08X tris=%zu batches=%zu vtx=%u lit=%u mtx=%u zbTris=%u cullTris=%u texTris=%u rects=%u zclr=%u textures=%zu%s",
                     dc, f2 ? "F3DEX2" : ex ? "F3DEX" : "Fast3D", rawDl, nTris, nBatches, g_stats.vtx, g_stats.litVtx, g_stats.mtx,
                     g_stats.zbTris, g_stats.cullTris, g_stats.texTris, g_stats.rects, g_stats.zClears, g_texCache.size(), newMax ? " [max]" : "");
    }
}

// El VI empieza a leer de `origin`: si es el framebuffer con el cuadro pendiente, se entrega con el fondo debajo
extern "C" void rcp_hle_vi_origin(const uint8_t* rdram, uint32_t origin) {
    if (g_viOrigin.exchange(origin) != origin) {
        ++g_viSwaps;
        static std::atomic<uint32_t> s_at{ 0 };
        g_shownOrigins[s_at++ % 8u] = origin;
    }
    if (!g_memPending.load()) return;
    std::lock_guard<std::mutex> parseLock(g_parseMutex);
    MemoryFrame* shown = nullptr;
    for (MemoryFrame& m : g_memFrames) if (m.pending && origin >= m.image && origin - m.image < 0x1000u) shown = &m;
    if (!rdram || !shown) return;
    shown->pending = false;
    g_memPending = g_memFrames[0].pending || g_memFrames[1].pending || g_memFrames[2].pending;
    if (shown->pixels == 0u) {  // sin fondo en la RDRAM: el borrado y lo dibujado despues
        if (shown->batches.empty()) return;
        {
            std::lock_guard<std::mutex> lk(g_triMutex);
            if (g_splitFrames && g_submittedRetain && g_takenSeq != g_submitSeq && g_submittedTris.size() < 200000u) {
                // La entrega anterior aun no se ha pintado: se suman, o se perderia lo que solo se dibuja una vez
                for (DrawBatch b : shown->batches) { b.first += (GLint)g_submittedTris.size(); g_submittedBatches.push_back(b); }
                g_submittedTris.insert(g_submittedTris.end(), shown->verts.begin(), shown->verts.end());
            } else { g_submittedTris = std::move(shown->verts); g_submittedBatches = std::move(shown->batches); }
            ++g_submitSeq;
            g_submittedRetain = g_splitFrames;
        }
        shown->verts.clear(); shown->batches.clear();
        g_frameCv.notify_one();
        ++g_drawCalls;
        return;
    }
    const uint32_t width = g_screenWidth.load();
    const uint32_t height = width ? visibleRows(std::min(shown->pixels / width, 480u)) : 0u;
    if (width < 160u || width > 640u || height < 100u || shown->image + (uint64_t)width * height * 2u > 0x00800000u) return;
    const uint32_t columns = visibleColumns(width);
    TexImage img{ (int)columns, (int)height, 2, 2, 1, std::vector<uint32_t>((size_t)columns * height), 0, ++g_texVersion, g_parseFrame };
    for (uint32_t at = 0; at < columns * height; ++at) {
        const uint32_t source = at / columns * width + at % columns;
        const uint16_t texel = *reinterpret_cast<const uint16_t*>(rdram + ((shown->image + source * 2u) ^ 2u));
        img.rgba[at] = from5551(texel) | 0xFF000000u;  // el bit de cobertura no es transparencia
    }
    std::vector<GlVertex> verts;
    const GlVertex q00{ -1.f, 1.f, 0.f, 1.f, 1.f, 1.f, 1.f, 1.f, 0.f, 0.f, 0.f, 0.f }, q10{ 1.f, 1.f, 0.f, 1.f, 1.f, 1.f, 1.f, 1.f, 1.f, 0.f, 1.f, 0.f };
    const GlVertex q01{ -1.f, -1.f, 0.f, 1.f, 1.f, 1.f, 1.f, 1.f, 0.f, 1.f, 0.f, 1.f }, q11{ 1.f, -1.f, 0.f, 1.f, 1.f, 1.f, 1.f, 1.f, 1.f, 1.f, 1.f, 1.f };
    verts = { q00, q10, q01, q10, q11, q01 };
    DrawState st{};
    st.cycle = 2; st.scissor = SCISSOR_FULL;
    std::vector<DrawBatch> batches{ { 0, 6, st } };
    for (DrawBatch b : shown->batches) { b.first += 6; batches.push_back(b); }
    verts.insert(verts.end(), shown->verts.begin(), shown->verts.end());
    shown->verts.clear(); shown->batches.clear();
    {
        std::lock_guard<std::mutex> lk(g_triMutex);
        if (!g_memTexture) { g_textures.push_back(std::move(img)); g_memTexture = (int)g_textures.size(); }
        else g_textures[g_memTexture - 1] = std::move(img);
        batches.front().st.tex = g_memTexture;
        g_submittedTris = std::move(verts); g_submittedBatches = std::move(batches); ++g_submitSeq;
        g_submittedRetain = false;
    }
    g_frameCv.notify_one();
    ++g_drawCalls;
}

#ifndef GL_FRAMEBUFFER_BINDING
#define GL_FRAMEBUFFER_BINDING 0x8CA6
#endif
extern "C" void rcp_hle_render_gl(int viewportW, int viewportH) {
    // Destino del cuadro: el framebuffer que ya hubiera enlazado quien llama (en Meta Quest, la superficie de OpenXR); 0 es la ventana
    GLint targetFboBinding = 0;
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &targetFboBinding);
    const GLuint targetFbo = (GLuint)targetFboBinding;
    static std::vector<DrawBatch> s_batches;  // copia propia del hilo GL
    static std::vector<GLuint> s_glTex;       // textura GL por indice de g_textures
    static std::vector<uint32_t> s_glVersion; // version de la ranura que contiene cada textura GL
    static uint32_t s_uploadedSeq = 0, s_evictions = 0;
    static bool s_retain = false;
    static GLsizeiptr s_vboCap = 0;
    static GLuint s_whiteTex = 0;
    static GLuint s_drawFbo = 0, s_colorRbo = 0, s_depthRbo = 0, s_resFbo = 0, s_resTex = 0;
    static int s_fboW = 0; static uint32_t s_fboRenderedSeq = 0;
    static GLint uTex = -1, uCc = -1, uAc = -1, uCc2 = -1, uAc2 = -1, uCycle = -1, uPrim = -1, uEnv = -1, uAlphaTest = -1;
    static GLint uTex1 = -1, uTwo = -1, uFog = -1, uFogColor = -1, uLod = -1, uK = -1, uKeyScale = -1, uKeyCenter = -1, uScreen = -1, uNoise = -1;
    static GLuint s_screenFbo = 0, s_screenTex = 0;  // copia de la superficie para las texturas que salen de ella
    static GLuint s_savedFbo[2] = {}, s_savedTex[2] = {};  // las que el juego guardo para pintarlas mas tarde (ScreenCopy)
    static GLuint s_prevFbo = 0, s_prevTex = 0;      // el cuadro anterior, si el nuevo lo lee
    if (g_glLost.exchange(false)) {  // contexto EGL nuevo: los objetos anteriores ya no existen
        g_rcpProg = g_rcpVao = g_rcpVbo = 0; s_screenFbo = s_screenTex = 0; s_savedFbo[0] = s_savedFbo[1] = s_savedTex[0] = s_savedTex[1] = 0; s_prevFbo = s_prevTex = 0; s_fboW = 0; s_fboRenderedSeq = 0; s_drawFbo = s_resFbo = s_colorRbo = s_depthRbo = s_resTex = 0; s_fboW = 0; s_vboCap = 0; s_uploadedSeq = 0; s_batches.clear();
        s_glTex.clear(); s_glVersion.clear(); s_whiteTex = 0;
    }
    GLint prevVao = 0; glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &prevVao);
    if (!g_rcpProg) {
        const char* vs = "#version 300 es\nlayout(location=0)in vec4 aP;layout(location=1)in vec4 aC;layout(location=2)in vec2 aUV;layout(location=3)in vec2 aUV1;"
                         "out vec4 vC;out highp vec2 vUV;out highp vec2 vUV1;void main(){vC=aC;vUV=aUV;vUV1=aUV1;gl_Position=aP;}\n";
        // Combinador de color RDP: (A - B) * C + D, en uno o dos ciclos, o copia directa del texel
        const char* fs = R"(#version 300 es
precision mediump float;
in vec4 vC; in highp vec2 vUV; in highp vec2 vUV1; out vec4 fC;
uniform sampler2D uTex; uniform sampler2D uTex1; uniform int uTwo; uniform int uFog; uniform vec4 uFogColor; uniform float uLod; uniform vec4 uK; uniform ivec4 uCc; uniform ivec4 uAc; uniform ivec4 uCc2; uniform ivec4 uAc2; uniform int uCycle;
uniform vec4 uPrim; uniform vec4 uEnv; uniform int uAlphaTest; uniform vec4 uKeyScale; uniform vec4 uKeyCenter; uniform int uScreen;
uniform highp vec4 uNoise;
vec4 t; vec4 t1; vec4 comb;
vec3 src(int i){ if(i==0) return comb.rgb; if(i==1) return t.rgb; if(i==2) return t1.rgb; if(i==3) return uPrim.rgb; if(i==4) return vC.rgb; if(i==5) return uEnv.rgb; return vec3(0.0); }
vec3 mulSrc(int i){ if(i<6) return src(i); if(i==6) return uKeyScale.rgb; if(i==7) return vec3(comb.a); if(i==8) return vec3(t.a); if(i==9) return vec3(t1.a); if(i==10) return vec3(uPrim.a); if(i==11) return vec3(vC.a); if(i==12) return vec3(uEnv.a); if(i==13||i==14) return vec3(uLod); if(i==15) return vec3(uK.y); return vec3(0.0); }
float asrc(int i){ if(i==0) return comb.a; if(i==1) return t.a; if(i==2) return t1.a; if(i==3) return uPrim.a; if(i==4) return vC.a; if(i==5) return uEnv.a; if(i==6) return 1.0; return 0.0; }
// G_CCMUX_NOISE (solo entra en A): un valor de 8 niveles por pixel de consola, k*0.25+0.125 leido como 9 bits con signo
vec3 noise(){
  highp vec2 p = floor(gl_FragCoord.xy * uNoise.x) + uNoise.y * vec2(37.0, 17.0);
  highp vec3 h = fract(vec3(p.xyx) * 0.1031); h += dot(h, h.yzx + 33.33);
  float n = floor(fract((h.x + h.y) * h.z) * 8.0) * 0.25 + 0.125;
  return vec3(n >= 1.5 ? n - 2.0 : n);
}
vec4 combine(ivec4 cc, ivec4 ac){
  vec3 a = cc.x==6 ? vec3(1.0) : (cc.x<6 ? src(cc.x) : (cc.x==7 ? noise() : vec3(0.0)));
  vec3 b = cc.y==6 ? uKeyCenter.rgb : (cc.y<6 ? src(cc.y) : (cc.y==7 ? vec3(uK.x) : vec3(0.0)));
  vec3 c = mulSrc(cc.z);
  vec3 d = cc.w==6 ? vec3(1.0) : (cc.w<6 ? src(cc.w) : vec3(0.0));
  float m = ac.z==0 ? 0.0 : (ac.z==6 ? uLod : asrc(ac.z));  // C de alfa: 0 = LOD_FRAC, 6 = PRIM_LOD_FRAC
  return clamp(vec4((a-b)*c+d, (asrc(ac.x)-asrc(ac.y))*m+asrc(ac.w)), 0.0, 1.0);
}
void main(){
  t = texture(uTex, vUV); if((uScreen&1)!=0) t.a = 1.0;
  t1 = uTwo==1 ? texture(uTex1, vUV1) : t; if((uScreen&2)!=0) t1.a = 1.0; comb = vec4(0.0);
  vec4 col = t;
  if(uCycle!=2){ col = combine(uCc, uAc); if(uCycle==1){ comb = col; vec4 first = t; t = t1; t1 = first; col = combine(uCc2, uAc2); } }  // 2o ciclo: texeles cambiados
  if((uAlphaTest==1 && col.a<0.5) || (uAlphaTest==2 && col.a<0.125)) discard;
  if(uFog==1) col.rgb = mix(col.rgb, uFogColor.rgb, vC.a); else if(uFog==2) col.rgb = mix(col.rgb, uFogColor.rgb, uFogColor.a); else if(uFog==3) col.a = uFogColor.a; else if(uFog==4) col.a = vC.a; else if(uFog==5) col = uFogColor; else if(uFog==6) col = vec4(uFogColor.rgb, vC.a);
  fC = col;
}
)";
        auto c = [](GLenum type, const char* src) {
            GLuint sh = glCreateShader(type); glShaderSource(sh, 1, &src, nullptr); glCompileShader(sh);
            GLint ok = 0; glGetShaderiv(sh, GL_COMPILE_STATUS, &ok);
            if (!ok) { char log[512] = {0}; glGetShaderInfoLog(sh, 511, nullptr, log); RCP_LOGI("RCP shader error: %s", log); }
            return sh; };
        GLuint v = c(GL_VERTEX_SHADER, vs), f = c(GL_FRAGMENT_SHADER, fs);
        g_rcpProg = glCreateProgram(); glAttachShader(g_rcpProg, v); glAttachShader(g_rcpProg, f); glLinkProgram(g_rcpProg);
        glDeleteShader(v); glDeleteShader(f);
        uTex = glGetUniformLocation(g_rcpProg, "uTex"); uCc = glGetUniformLocation(g_rcpProg, "uCc"); uAc = glGetUniformLocation(g_rcpProg, "uAc");
        uCc2 = glGetUniformLocation(g_rcpProg, "uCc2"); uAc2 = glGetUniformLocation(g_rcpProg, "uAc2"); uCycle = glGetUniformLocation(g_rcpProg, "uCycle");
        uPrim = glGetUniformLocation(g_rcpProg, "uPrim"); uEnv = glGetUniformLocation(g_rcpProg, "uEnv"); uAlphaTest = glGetUniformLocation(g_rcpProg, "uAlphaTest");
        glGenVertexArrays(1, &g_rcpVao); glGenBuffers(1, &g_rcpVbo);
        glBindVertexArray(g_rcpVao); glBindBuffer(GL_ARRAY_BUFFER, g_rcpVbo);
        glEnableVertexAttribArray(0); glVertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, sizeof(GlVertex), (void*)0);
        glEnableVertexAttribArray(1); glVertexAttribPointer(1, 4, GL_FLOAT, GL_FALSE, sizeof(GlVertex), (void*)(4 * sizeof(float)));
        glEnableVertexAttribArray(2); glVertexAttribPointer(2, 2, GL_FLOAT, GL_FALSE, sizeof(GlVertex), (void*)(8 * sizeof(float)));
        glEnableVertexAttribArray(3); glVertexAttribPointer(3, 2, GL_FLOAT, GL_FALSE, sizeof(GlVertex), (void*)(10 * sizeof(float)));
        uTex1 = glGetUniformLocation(g_rcpProg, "uTex1"); uTwo = glGetUniformLocation(g_rcpProg, "uTwo"); uFog = glGetUniformLocation(g_rcpProg, "uFog");
        uFogColor = glGetUniformLocation(g_rcpProg, "uFogColor"); uLod = glGetUniformLocation(g_rcpProg, "uLod");
        uKeyScale = glGetUniformLocation(g_rcpProg, "uKeyScale"); uKeyCenter = glGetUniformLocation(g_rcpProg, "uKeyCenter");
        uK = glGetUniformLocation(g_rcpProg, "uK"); uScreen = glGetUniformLocation(g_rcpProg, "uScreen");
        uNoise = glGetUniformLocation(g_rcpProg, "uNoise");
        const uint32_t white = 0xFFFFFFFFu;
        glActiveTexture(GL_TEXTURE0);
        glGenTextures(1, &s_whiteTex); glBindTexture(GL_TEXTURE_2D, s_whiteTex);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, &white);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glUseProgram(g_rcpProg); glUniform1i(uTex, 0); glUniform1i(uTex1, 1);
        GLint linked = 0, depthBits = 0; glGetProgramiv(g_rcpProg, GL_LINK_STATUS, &linked); glGetIntegerv(GL_DEPTH_BITS, &depthBits);
        while (glGetError() != GL_NO_ERROR) {}  // el nucleo de OpenGL de Windows no admite GL_DEPTH_BITS: que no quede como error del siguiente aviso
        RCP_LOGI("RCP GL init: link=%d depthBits=%d", linked, depthBits);
    }
    glBindVertexArray(g_rcpVao); glBindBuffer(GL_ARRAY_BUFFER, g_rcpVbo);
    glActiveTexture(GL_TEXTURE0);
    PerfScope perfRender(g_perfRenderNs);
    {
        std::lock_guard<std::mutex> lk(g_triMutex);
        if (g_submitSeq != s_uploadedSeq) {
            PerfScope perfUpload(g_perfUploadNs);
            GLsizeiptr bytes = (GLsizeiptr)(g_submittedTris.size() * sizeof(GlVertex));
            if (bytes > s_vboCap) s_vboCap = bytes * 2;
            glBufferData(GL_ARRAY_BUFFER, s_vboCap, nullptr, GL_STREAM_DRAW);  // almacen nuevo: no esperar al cuadro anterior
            glBufferSubData(GL_ARRAY_BUFFER, 0, bytes, g_submittedTris.data());
            s_batches = g_submittedBatches; s_uploadedSeq = g_takenSeq = g_submitSeq; s_retain = g_submittedRetain;
            if (s_evictions != g_evictions) {  // liberar la memoria de video de las texturas descartadas
                s_evictions = g_evictions;
                for (size_t i = 0; i < s_glTex.size(); ++i)
                    if (s_glTex[i] && (i >= g_textures.size() || g_textures[i].version != s_glVersion[i])) { glDeleteTextures(1, &s_glTex[i]); s_glTex[i] = 0; }
            }
            // Subir a GL solo las texturas de este cuadro que aun no estan (o cuya ranura cambio de contenido)
            size_t uploaded = 0;
            for (const DrawBatch& b : s_batches) {
                for (int idx : { b.st.tex - 1, b.st.tex1 - 1 }) {
                    if (idx < 0 || !((size_t)idx < g_textures.size())) continue;
                    if (s_glTex.size() <= (size_t)idx) { s_glTex.resize((size_t)idx + 1, 0); s_glVersion.resize((size_t)idx + 1, 0); }
                    const TexImage& im = g_textures[idx];
                    if (!im.version || (s_glTex[idx] && s_glVersion[idx] == im.version)) continue;
                    auto wrap = [](uint8_t w) { return w == 0 ? GL_REPEAT : (w == 1 ? GL_MIRRORED_REPEAT : GL_CLAMP_TO_EDGE); };
                    if (!s_glTex[idx]) glGenTextures(1, &s_glTex[idx]);
                    glBindTexture(GL_TEXTURE_2D, s_glTex[idx]);
                    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, im.w, im.h, 0, GL_RGBA, GL_UNSIGNED_BYTE, im.rgba.data());
                    const GLint filter = im.linear ? GL_LINEAR : GL_NEAREST;
                    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, filter); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, filter);
                    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, wrap(im.wrapS)); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, wrap(im.wrapT));
                    s_glVersion[idx] = im.version;
                    uploaded++;
                }
            }
            static uint32_t s_logged = 0;
            if (uploaded && s_logged < 12) { ++s_logged; RCP_LOGI("RCP GL: %zu texturas subidas (indices %zu) glError=0x%X", uploaded, s_glTex.size(), glGetError()); }
        }
    }
    if (s_batches.empty()) { glBindVertexArray((GLuint)prevVao); glBindBuffer(GL_ARRAY_BUFFER, 0); return; }
    float asp = (float)viewportW / (float)viewportH, tAsp = 4.f / 3.f;
    int dstW = (asp > tAsp) ? (int)(viewportH * tAsp) : viewportW, dstH = (asp > tAsp) ? viewportH : (int)(viewportW / tAsp);
    if (g_stretch.load()) { dstW = viewportW; dstH = viewportH; }
    const int dstX = (viewportW - dstW) / 2, dstY = (viewportH - dstH) / 2;

    
    static int s_fboH = 0, s_fboMsaa = -1;
    const int scale = g_renderScale.load(), reqMsaa = g_msaaSamples.load();
    const int fbW = 320 * scale, fbH = 240 * scale;

    if (s_drawFbo && (s_fboW != fbW || s_fboH != fbH || s_fboMsaa != reqMsaa)) {
        glDeleteFramebuffers(1, &s_drawFbo); s_drawFbo = 0; s_fboRenderedSeq = 0;
        if (s_colorRbo) { glDeleteRenderbuffers(1, &s_colorRbo); s_colorRbo = 0; }
        if (s_depthRbo) { glDeleteRenderbuffers(1, &s_depthRbo); s_depthRbo = 0; }
        if (s_resFbo) { glDeleteFramebuffers(1, &s_resFbo); s_resFbo = 0; }
        if (s_resTex) { glDeleteRenderbuffers(1, &s_resTex); s_resTex = 0; }
        if (s_screenFbo) { glDeleteFramebuffers(1, &s_screenFbo); s_screenFbo = 0; }
        if (s_screenTex) { glDeleteTextures(1, &s_screenTex); s_screenTex = 0; }
        for (int i = 0; i < 2; ++i) {
            if (s_savedFbo[i]) { glDeleteFramebuffers(1, &s_savedFbo[i]); s_savedFbo[i] = 0; }
            if (s_savedTex[i]) { glDeleteTextures(1, &s_savedTex[i]); s_savedTex[i] = 0; }
        }
        if (s_prevFbo) { glDeleteFramebuffers(1, &s_prevFbo); s_prevFbo = 0; }
        if (s_prevTex) { glDeleteTextures(1, &s_prevTex); s_prevTex = 0; }
    }
    if (!s_drawFbo && glGenFramebuffers) {
        glGenFramebuffers(1, &s_drawFbo);
        glBindFramebuffer(GL_FRAMEBUFFER, s_drawFbo);
        glGenRenderbuffers(1, &s_colorRbo);
        glBindRenderbuffer(GL_RENDERBUFFER, s_colorRbo);
        if (reqMsaa > 0 && glRenderbufferStorageMultisample)
            glRenderbufferStorageMultisample(GL_RENDERBUFFER, reqMsaa, GL_RGBA8, fbW, fbH);
        else
            glRenderbufferStorage(GL_RENDERBUFFER, GL_RGBA8, fbW, fbH);
        glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, s_colorRbo);

        glGenRenderbuffers(1, &s_depthRbo);
        glBindRenderbuffer(GL_RENDERBUFFER, s_depthRbo);
        if (reqMsaa > 0 && glRenderbufferStorageMultisample)
            glRenderbufferStorageMultisample(GL_RENDERBUFFER, reqMsaa, GL_DEPTH24_STENCIL8, fbW, fbH);
        else
            glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH24_STENCIL8, fbW, fbH);
        glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, s_depthRbo);
        s_fboW = fbW; s_fboH = fbH; s_fboMsaa = reqMsaa;
    }

    const bool useFbo = (s_drawFbo != 0);
    const int vw = useFbo ? fbW : dstW, vh = useFbo ? fbH : dstH;
    const int vx = useFbo ? 0 : dstX, vy = useFbo ? 0 : dstY;
    glBindFramebuffer(GL_FRAMEBUFFER, useFbo ? s_drawFbo : targetFbo);
    glViewport(vx, vy, vw, vh);
    glUseProgram(g_rcpProg);
    // Ruido del combinador: a la resolucion de la consola y distinto en cada entrega
    glUniform4f(uNoise, 320.f / (float)vw, (float)(s_uploadedSeq % 61u), 0.f, 0.f);
    glDepthMask(GL_TRUE); glClearDepthf(1.f); glStencilMask(0xFFu); glClearStencil(0);
    GLuint boundTex = ~0u;
    auto copySurface = [&](GLuint& fbo, GLuint& copy) {
        if (!fbo) {
            glGenTextures(1, &copy); glBindTexture(GL_TEXTURE_2D, copy);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, fbW, fbH, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            glGenFramebuffers(1, &fbo); glBindFramebuffer(GL_FRAMEBUFFER, fbo);
            glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, copy, 0);
            boundTex = ~0u;
        }
        glDisable(GL_SCISSOR_TEST);  // tambien recorta las copias
        glBindFramebuffer(GL_READ_FRAMEBUFFER, s_drawFbo); glBindFramebuffer(GL_DRAW_FRAMEBUFFER, fbo);
        glBlitFramebuffer(0, 0, fbW, fbH, 0, 0, fbW, fbH, GL_COLOR_BUFFER_BIT, GL_NEAREST);
        glBindFramebuffer(GL_FRAMEBUFFER, s_drawFbo);
        glEnable(GL_SCISSOR_TEST);
    };
    // Antes de borrar, la superficie aun tiene el cuadro anterior
    if (useFbo && glBlitFramebuffer && s_fboRenderedSeq != 0 && s_fboRenderedSeq != s_uploadedSeq)
        for (const DrawBatch& b : s_batches)
            if (b.st.screenTex & (32 | 64)) { copySurface(s_prevFbo, s_prevTex); glDisable(GL_SCISSOR_TEST); break; }
    // Conservando la superficie, cada entrega se dibuja una sola vez (lo translucido se acumularia) y sin borrar el color
    const bool keep = useFbo && s_retain && s_fboRenderedSeq != 0;
    const bool redraw = !keep || s_fboRenderedSeq != s_uploadedSeq;
    if (useFbo) { glClearColor(0.f, 0.f, 0.f, 1.f); glClear((keep ? 0 : GL_COLOR_BUFFER_BIT) | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT); }
    else glClear(GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
    glFrontFace(GL_CCW); glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    auto color = [](GLint loc, uint32_t c) { glUniform4f(loc, ((c>>24)&255u)/255.f, ((c>>16)&255u)/255.f, ((c>>8)&255u)/255.f, (c&255u)/255.f); };
    // Solo se cambia en GL lo que difiere del lote anterior
    const DrawState* prev = nullptr;
    // En la N64 las calcomanias pasan la prueba de profundidad contra la superficie que cubren; en GL hay que
    // adelantarlas un poco para que no se alternen con ella (parpadeo)
    glPolygonOffset(-2.0f, -2.0f);
    glEnable(GL_SCISSOR_TEST);
    bool zMasked = false;  // ya hay pixeles marcados: ahi la Z de la consola quedo delante de todo y la prueba falla
    // Plantilla: bit 0 = marca de sombra por volumen (zMask), bit 1 = aqui ya se ha escrito Z
    int stencilMode = -1;
    const bool keepSurface = g_keepSurface.load();
    bool screenStale = true;  // hay dibujo posterior a la ultima copia de la superficie
    if (redraw) for (const DrawBatch& b : s_batches) {
        const DrawState& s = b.st;
        if (!b.count && !(s.screenTex & 4)) { screenStale = true; continue; }  // corte de tanda (cutScreenRun)
        if (s.screenTex & 4) {
            if (useFbo && glBlitFramebuffer) copySurface(s_savedFbo[s.screenTex >> 7], s_savedTex[s.screenTex >> 7]);
            continue;
        }
        // Una copia vale para todos los lotes seguidos que leen de la pantalla
        if (!(s.screenTex & 3)) screenStale = true;
        else if (screenStale && useFbo && glBlitFramebuffer) { copySurface(s_screenFbo, s_screenTex); screenStale = false; }
        if (!prev || !(s.scissor == prev->scissor)) {
            const int x0 = (int)std::lround(s.scissor.x0 / 65535.f * vw), x1 = (int)std::lround(s.scissor.x1 / 65535.f * vw);
            const int y0 = (int)std::lround(s.scissor.y0 / 65535.f * vh), y1 = (int)std::lround(s.scissor.y1 / 65535.f * vh);
            glScissor(vx + x0, vy + vh - y1, std::max(0, x1 - x0), std::max(0, y1 - y0));  // GL cuenta desde abajo
        }
        // Una calcomania translucida no pasa nunca donde la Z sigue recien borrada (ZMODE_DEC del RDP). ISS 64 dibuja asi las
        // sombras: siluetas que solo escriben Z sobre un cesped sin Z y encima un cuadrado oscuro en modo calcomania. Los
        // juegos que dibujan poco a poco sobre la misma superficie (g_keepSurface) tienen parte de su Z en entregas
        // anteriores, que aqui ya no esta: a ellos no se les exige
        const bool onlyOnZ = !keepSurface && s.decal && s.depthCmp && !s.depthWrite && s.blend && s.blend != 2;
        const bool clear0 = zMasked && s.depthCmp;  // donde hay marca de sombra la prueba falla
        const int mode = s.zClear ? 6 : s.zMask ? 1 : onlyOnZ ? 2 : s.depthWrite ? (clear0 ? 3 : 4) : (clear0 ? 5 : 0);
        if (mode != stencilMode) {
            if (mode == 0) glDisable(GL_STENCIL_TEST);
            else {
                glEnable(GL_STENCIL_TEST);
                glStencilMask(mode == 1 ? 0x01u : mode == 6 ? 0x03u : 0x02u);
                if (mode == 1) glStencilFunc(GL_ALWAYS, 1, 0xFFu);
                else if (mode == 6) glStencilFunc(GL_ALWAYS, 0, 0xFFu);  // la Z recien borrada no tiene marcas
                else if (mode == 2) glStencilFunc(GL_EQUAL, 2, 0x03u);
                else if (mode == 3) glStencilFunc(GL_EQUAL, 2, 0x01u);
                else if (mode == 4) glStencilFunc(GL_ALWAYS, 2, 0xFFu);
                else glStencilFunc(GL_EQUAL, 0, 0x01u);
                glStencilOp(GL_KEEP, GL_KEEP, mode == 1 || mode == 3 || mode == 4 || mode == 6 ? GL_REPLACE : GL_KEEP);
            }
            const bool wasMask = stencilMode == 1 || stencilMode == 6;
            stencilMode = mode;
            if (mode == 1 || mode == 6) glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
            else if (wasMask) glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        }
        if (s.zMask) zMasked = true;
        else if (s.zClear) zMasked = false;
        if (!prev || s.depthTest != prev->depthTest) { if (s.depthTest) glEnable(GL_DEPTH_TEST); else glDisable(GL_DEPTH_TEST); }
        if (!prev || s.depthCmp != prev->depthCmp || s.zStrict != prev->zStrict)
            glDepthFunc(!s.depthCmp ? GL_ALWAYS : s.zStrict ? GL_LESS : GL_LEQUAL);
#ifdef N64_WINDOWS
        // GL_DEPTH_CLAMP: evita recortar el cielo lejano sin Z-cmp, y lo cercano con los microcodigos .NoN (Top Gear
        // Rally contra un muro: media pantalla se quedaba sin pintar)
        if (!prev || s.depthCmp != prev->depthCmp || s.noNear != prev->noNear) {
            if (s.depthCmp && !s.noNear) glDisable(0x864Fu); else glEnable(0x864Fu);
        }
#endif
        if (!prev || s.depthWrite != prev->depthWrite) glDepthMask(s.depthWrite ? GL_TRUE : GL_FALSE);
        if (!prev || s.decal != prev->decal) { if (s.decal) glEnable(GL_POLYGON_OFFSET_FILL); else glDisable(GL_POLYGON_OFFSET_FILL); }
        if (!prev || s.cull != prev->cull) { if (s.cull) { glEnable(GL_CULL_FACE); glCullFace(s.cull == 1 ? GL_FRONT : GL_BACK); } else glDisable(GL_CULL_FACE); }
        if (!prev || s.blend != prev->blend) {
            if (s.blend) {
                static const GLenum kSource[] = { GL_SRC_ALPHA, GL_ZERO, GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ONE };
                static const GLenum kMemory[] = { GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE, GL_SRC_ALPHA, GL_SRC_ALPHA };
                glEnable(GL_BLEND); glBlendFunc(kSource[s.blend - 1], kMemory[s.blend - 1]);
            }
            else glDisable(GL_BLEND);
        }
        if (!prev || s.cc0 != prev->cc0 || s.cc1 != prev->cc1) {
            glUniform4i(uCc, (s.cc0>>20)&15, (s.cc1>>28)&15, (s.cc0>>15)&31, (s.cc1>>15)&7);
            glUniform4i(uAc, (s.cc0>>12)&7, (s.cc1>>12)&7, (s.cc0>>9)&7, (s.cc1>>9)&7);
            glUniform4i(uCc2, (s.cc0>>5)&15, (s.cc1>>24)&15, s.cc0&31, (s.cc1>>6)&7);
            glUniform4i(uAc2, (s.cc1>>21)&7, (s.cc1>>3)&7, (s.cc1>>18)&7, s.cc1&7);
        }
        if (!prev || s.cycle != prev->cycle) glUniform1i(uCycle, s.cycle);
        if (!prev || s.prim != prev->prim) color(uPrim, s.prim);
        if (!prev || s.env != prev->env) color(uEnv, s.env);
        if (!prev || s.keyScale != prev->keyScale) color(uKeyScale, s.keyScale);
        if (!prev || s.keyCenter != prev->keyCenter) color(uKeyCenter, s.keyCenter);
        if (!prev || s.alphaTest != prev->alphaTest) glUniform1i(uAlphaTest, s.alphaTest);
        const int idx = s.tex - 1;
        const GLuint saved = s_savedTex[s.screenTex >> 7];
        const GLuint tex = (s.screenTex & 8) && saved ? saved
            : (s.screenTex & 32) && s_prevTex ? s_prevTex
            : (s.screenTex & 1) && s_screenTex ? s_screenTex
            : (idx >= 0 && (size_t)idx < s_glTex.size() && s_glTex[idx]) ? s_glTex[idx] : s_whiteTex;
        if (tex != boundTex) { glBindTexture(GL_TEXTURE_2D, tex); boundTex = tex; }
        if (!prev || s.tex1 != prev->tex1 || s.screenTex != prev->screenTex) {
            const int idx1 = s.tex1 - 1;
            const GLuint second = (s.screenTex & 16) && s_savedTex[s.screenTex >> 7] ? s_savedTex[s.screenTex >> 7]
                : (s.screenTex & 64) && s_prevTex ? s_prevTex
                : (s.screenTex & 2) ? s_screenTex : (idx1 >= 0 && (size_t)idx1 < s_glTex.size()) ? s_glTex[idx1] : 0u;
            glUniform1i(uTwo, second != 0);
            if (second) { glActiveTexture(GL_TEXTURE1); glBindTexture(GL_TEXTURE_2D, second); glActiveTexture(GL_TEXTURE0); }
        }
        if (!prev || s.screenTex != prev->screenTex) glUniform1i(uScreen, ((s.screenTex & (1 | 8 | 32)) ? 1 : 0) | ((s.screenTex & (2 | 16 | 64)) ? 2 : 0));  // alfa opaco
        if (!prev || s.fog != prev->fog) glUniform1i(uFog, s.fog);
        if (!prev || s.fogColor != prev->fogColor) color(uFogColor, s.fogColor);
        if (!prev || s.primLod != prev->primLod) glUniform1f(uLod, s.primLod / 255.f);
        if (!prev || s.convert != prev->convert) glUniform4f(uK, convertK4(s.convert), convertK5(s.convert), 0.f, 0.f);
        glDrawArrays(GL_TRIANGLES, b.first, b.count);
        prev = &s;
    }
    if (useFbo) s_fboRenderedSeq = s_uploadedSeq;
    ++g_perfRenders; g_perfGlDraws += (uint32_t)s_batches.size();
    // Restaurar estado para el HUD tactil que dibuja main.cpp a continuacion
    glDisable(GL_DEPTH_TEST); glDisable(GL_CULL_FACE); glDisable(GL_BLEND); glDepthMask(GL_TRUE);
    glDisable(GL_POLYGON_OFFSET_FILL); glDisable(GL_SCISSOR_TEST);
    glDisable(GL_STENCIL_TEST); glStencilMask(0xFFu); glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
#ifdef N64_WINDOWS
    glDisable(0x864Fu);
#endif
    glActiveTexture(GL_TEXTURE1); glBindTexture(GL_TEXTURE_2D, 0); glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, 0);
    if (useFbo && glBlitFramebuffer) {
        GLuint readFbo = s_drawFbo;
        if (reqMsaa > 0) {
            if (!s_resFbo) {
                glGenFramebuffers(1, &s_resFbo);
                glBindFramebuffer(GL_FRAMEBUFFER, s_resFbo);
                glGenRenderbuffers(1, &s_resTex);
                glBindRenderbuffer(GL_RENDERBUFFER, s_resTex);
                glRenderbufferStorage(GL_RENDERBUFFER, GL_RGBA8, fbW, fbH);
                glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, s_resTex);
            }
            glBindFramebuffer(GL_READ_FRAMEBUFFER, s_drawFbo);
            glBindFramebuffer(GL_DRAW_FRAMEBUFFER, s_resFbo);
            glBlitFramebuffer(0, 0, fbW, fbH, 0, 0, fbW, fbH, GL_COLOR_BUFFER_BIT, GL_NEAREST);
            readFbo = s_resFbo;
        }
        glBindFramebuffer(GL_READ_FRAMEBUFFER, readFbo);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, targetFbo);
        glBlitFramebuffer(0, 0, fbW, fbH, dstX, dstY, dstX + dstW, dstY + dstH, GL_COLOR_BUFFER_BIT, (fbW >= dstW || scale == 1) ? GL_NEAREST : GL_LINEAR);
        glBindFramebuffer(GL_READ_FRAMEBUFFER, targetFbo);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, targetFbo);
        glBindFramebuffer(GL_FRAMEBUFFER, targetFbo);
    }
    glBindVertexArray((GLuint)prevVao); glBindBuffer(GL_ARRAY_BUFFER, 0);
    glViewport(0, 0, viewportW, viewportH);
}
