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
#include <chrono>
#include <condition_variable>

#define RCP_LOGI(...) __android_log_print(ANDROID_LOG_INFO, "N64RecompPort", __VA_ARGS__)

// x,y,z,w en espacio de recorte (MVP ya aplicada); u,v en texeles.
struct GlVertex { float x, y, z, w, r, g, b, a, u, v; };
// Estado RDP/RSP de un lote. cull: bit0 = CULL_FRONT, bit1 = CULL_BACK. tex: indice+1 en g_textures (0 = sin textura)
struct DrawState {
    uint32_t cc0, cc1, prim, env;
    int32_t tex;
    uint8_t depthTest, depthCmp, depthWrite, blend, alphaTest, cull;
    bool operator==(const DrawState&) const = default;
};
struct DrawBatch { GLint first; GLsizei count; DrawState st; };
struct RspLight { float r, g, b, x, y, z; };
struct FrameBuild { std::vector<GlVertex> verts; std::vector<DrawBatch> batches; };
struct FrameStats { uint32_t vtx, litVtx, mtx, zbTris, cullTris, texTris, rects, zClears; };
// Descriptor de tile RDP (G_SETTILE / G_SETTILESIZE). uls..lrt en 10.2; line y tmem en palabras de 64 bits
struct TileDesc { uint8_t fmt, siz, palette, cms, cmt, masks, maskt, shifts, shiftt; uint16_t line, tmem, uls, ult, lrs, lrt; };
struct TexImage { int w, h; uint8_t wrapS, wrapT; std::vector<uint32_t> rgba; };  // wrap: 0 repeat, 1 mirror, 2 clamp

// G_SETCOMBINE equivalente a "color y alfa = SHADE"
static const uint32_t CC_SHADE0 = (15u<<20) | (31u<<15) | (7u<<12) | (7u<<9);
static const uint32_t CC_SHADE1 = (15u<<28) | (4u<<15) | (7u<<12) | (4u<<9);
static const size_t MAX_TEXTURES = 1500;

// Bits de geometry mode comunes a Fast3D y F3DEX2 (los de culling cambian segun ucode)
static const uint32_t GEO_ZBUFFER = 0x00000001u, GEO_LIGHTING = 0x00020000u;

static std::vector<uint8_t> g_dmem(4096, 0);
static std::vector<uint32_t> g_segments(16, 0);
static std::vector<GlVertex> g_vtxBuf(64);
static float g_projMtx[16], g_mvStack[16][16], g_mvp[16];
static int g_mvTop = 0;
static float g_fillR = 0.f, g_fillG = 0.f, g_fillB = 0.f;
static uint32_t g_primColor = 0xFFFFFFFFu, g_envColor = 0xFFFFFFFFu;
static uint32_t g_cc0 = CC_SHADE0, g_cc1 = CC_SHADE1, g_otherL = 0;
// Texturas: TMEM de 4 KB, paleta (mitad alta de TMEM), 8 tiles
static uint8_t g_tmem[4096];
static uint16_t g_tlut[256];
static TileDesc g_tiles[8];
static uint32_t g_timgAddr = 0, g_timgWidth = 1;
static uint8_t g_timgSiz = 0;
static int g_texTile = 0, g_curTex = 0;
static bool g_texDirty = true;
static float g_texW = 1.f, g_texH = 1.f;
static std::vector<TexImage> g_textures;                  // protegido por g_triMutex
static std::unordered_map<uint64_t, int> g_texCache;      // solo el parser
static uint32_t g_texGen = 1, g_submittedGen = 1;         // protegidos por g_triMutex
static uint32_t g_geomMode = 0;
static bool g_f3dex2 = false, g_texOn = false;
static float g_texScaleS = 1.f, g_texScaleT = 1.f;
static RspLight g_lights[8];
static int g_numDirLights = 1;
static uint32_t g_colorImg = 0, g_depthImg = 0;
static FrameStats g_stats{};
static std::mutex g_parseMutex;  // el parser se invoca desde el hilo CPU y desde el bucle principal
static std::mutex g_triMutex;
static std::condition_variable g_frameCv;  // avisa de un cuadro nuevo (con g_triMutex)
static std::vector<GlVertex> g_submittedTris;
static std::vector<DrawBatch> g_submittedBatches;
static uint32_t g_submitSeq = 0;
static std::atomic<uint32_t> g_drawCalls{ 0 };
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
    std::fill(g_dmem.begin(), g_dmem.end(), 0);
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

extern "C" uint32_t rcp_hle_wait_frame(uint32_t lastSeq, uint32_t timeoutMs) {
    std::unique_lock<std::mutex> lk(g_triMutex);
    g_frameCv.wait_for(lk, std::chrono::milliseconds(timeoutMs), [lastSeq] { return g_submitSeq != lastSeq; });
    return g_submitSeq;
}

static uint32_t resolveAddr(uint32_t addr) {
    if (addr == 0) return 0;
    if (addr >= 0x80000000u && !(addr >= 0xC0000000u)) return addr & 0x007FFFFFu;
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

// Iluminacion RSP basica: ambiente + luces direccionales, normal transformada por la modelview
static void shadeVertex(float nx, float ny, float nz, float& r, float& g, float& b) {
    const float* m = g_mvStack[g_mvTop];
    float tx = m[0]*nx + m[4]*ny + m[8]*nz, ty = m[1]*nx + m[5]*ny + m[9]*nz, tz = m[2]*nx + m[6]*ny + m[10]*nz;
    float len = std::sqrt(tx*tx + ty*ty + tz*tz);
    if (len > 0.0001f) { tx /= len; ty /= len; tz /= len; }
    const RspLight& amb = g_lights[std::min(g_numDirLights, 7)];
    r = amb.r; g = amb.g; b = amb.b;
    for (int i = 0; !(i >= g_numDirLights) && !(i >= 7); ++i) {
        const RspLight& l = g_lights[i];
        float ll = std::sqrt(l.x*l.x + l.y*l.y + l.z*l.z);
        if (!(ll > 0.0001f)) continue;
        float d = std::max(0.f, (tx*l.x + ty*l.y + tz*l.z) / ll);
        r += l.r * d; g += l.g * d; b += l.b * d;
    }
    r = std::min(r, 1.f); g = std::min(g, 1.f); b = std::min(b, 1.f);
}

static void loadVertices(const uint8_t* r, uint32_t va, uint32_t v0, uint32_t n) {
    if (n > 64 || v0 + n > 64 || va == 0 || va + n * 16 > 0x00800000u) return;
    for (uint32_t i = 0; !(i >= n); ++i) {
        uint32_t vp = va + i * 16;
        float vx = (float)rdBE16S(r, vp), vy = (float)rdBE16S(r, vp+2), vz = (float)rdBE16S(r, vp+4);
        float cx = g_mvp[0]*vx + g_mvp[4]*vy + g_mvp[8]*vz + g_mvp[12];
        float cy = g_mvp[1]*vx + g_mvp[5]*vy + g_mvp[9]*vz + g_mvp[13];
        float cz = g_mvp[2]*vx + g_mvp[6]*vy + g_mvp[10]*vz + g_mvp[14];
        float cw = g_mvp[3]*vx + g_mvp[7]*vy + g_mvp[11]*vz + g_mvp[15];
        // vp+8 / vp+10: s,t en S10.5, escalados por G_TEXTURE
        float tu = (float)rdBE16S(r, vp+8) * g_texScaleS / 32.f, tv = (float)rdBE16S(r, vp+10) * g_texScaleT / 32.f;
        float cr = rdByte(r,vp+12)/255.f, cg = rdByte(r,vp+13)/255.f, cb = rdByte(r,vp+14)/255.f;
        if (g_geomMode & GEO_LIGHTING) {  // bytes 12..14 son la normal, no el color
            shadeVertex((float)(int8_t)rdByte(r,vp+12), (float)(int8_t)rdByte(r,vp+13), (float)(int8_t)rdByte(r,vp+14), cr, cg, cb);
            g_stats.litVtx++;
        }
        g_stats.vtx++;
        g_vtxBuf[v0+i] = { cx, cy, cz, cw, cr, cg, cb, rdByte(r,vp+15)/255.f, tu, tv };  // PRIM/ENV los aplica el combinador
    }
}

static void loadLight(const uint8_t* r, uint32_t a, int slot) {
    if (slot < 0 || slot >= 8 || a == 0 || a + 16 > 0x00800000u) return;
    g_lights[slot] = { rdByte(r,a)/255.f, rdByte(r,a+1)/255.f, rdByte(r,a+2)/255.f,
                       (float)(int8_t)rdByte(r,a+8), (float)(int8_t)rdByte(r,a+9), (float)(int8_t)rdByte(r,a+10) };
}

// ---- TMEM y comandos de textura -------------------------------------------------------------

static void tmemCopy(const uint8_t* r, uint32_t src, uint32_t dst, uint32_t bytes) {
    for (uint32_t i = 0; !(i >= bytes) && !(dst + i >= 4096u); ++i) g_tmem[dst + i] = rdByte(r, src + i);
}

static void loadBlock(const uint8_t* r, uint32_t w0, uint32_t w1) {
    const TileDesc& t = g_tiles[(w1>>24)&7u];
    uint32_t uls = (w0>>12)&0xFFFu, ult = w0&0xFFFu, lrs = (w1>>12)&0xFFFu;  // enteros, no 10.2
    uint32_t src = g_timgAddr + (((ult * g_timgWidth + uls) << g_timgSiz) >> 1);
    tmemCopy(r, src, t.tmem * 8u, ((lrs + 1u) << g_timgSiz) >> 1);
    g_texDirty = true;
}

static void loadTile(const uint8_t* r, uint32_t w0, uint32_t w1) {
    const TileDesc& t = g_tiles[(w1>>24)&7u];
    uint32_t uls = ((w0>>12)&0xFFFu)>>2, ult = (w0&0xFFFu)>>2, lrs = ((w1>>12)&0xFFFu)>>2, lrt = (w1&0xFFFu)>>2;
    if (!(lrs >= uls) || !(lrt >= ult)) return;
    uint32_t rowBytes = (((lrs - uls + 1u) << g_timgSiz) + 1u) >> 1;
    for (uint32_t y = ult; !(y > lrt) && !((y - ult) * t.line * 8u >= 4096u); ++y)
        tmemCopy(r, g_timgAddr + (((y * g_timgWidth + uls) << g_timgSiz) >> 1), t.tmem * 8u + (y - ult) * t.line * 8u, rowBytes);
    g_texDirty = true;
}

static void loadTlut(const uint8_t* r, uint32_t w1) {
    const TileDesc& t = g_tiles[(w1>>24)&7u];
    uint32_t count = ((w1>>14)&0x3FFu) + 1u, base = (t.tmem >= 256u) ? t.tmem - 256u : 0u;
    for (uint32_t i = 0; !(i >= count) && !(i >= 256u); ++i) g_tlut[(base + i) & 255u] = rdBE16U(r, g_timgAddr + i * 2u);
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

// Dimension efectiva y modo de envoltura de un eje a partir de mask y clamp/mirror
static int texAxis(int tileSize, int mask, int cm, uint8_t& wrap) {
    wrap = 2;
    if (mask == 0 || mask > 10) return tileSize;
    int m = 1 << mask;
    if ((cm & 2) && !(tileSize > m)) return tileSize;
    wrap = (cm & 1) ? 1 : 0;
    return m;
}

static inline uint32_t rgba32(uint32_t r, uint32_t g, uint32_t b, uint32_t a) { return r | (g << 8) | (b << 16) | (a << 24); }
static inline uint32_t from5551(uint16_t c) {
    uint32_t r = (c>>11)&31u, g = (c>>6)&31u, b = (c>>1)&31u;
    return rgba32((r<<3)|(r>>2), (g<<3)|(g>>2), (b<<3)|(b>>2), (c&1u) ? 255u : 0u);
}

static uint32_t decodeTexel(const TileDesc& t, uint32_t row, int x) {
    auto byteAt = [](uint32_t p) -> uint32_t { return g_tmem[p & 4095u]; };
    uint32_t v = 0;
    if (t.siz == 0) { uint32_t b = byteAt(row + x/2); v = (x & 1) ? (b & 15u) : (b >> 4); }
    else if (t.siz == 1) v = byteAt(row + x);
    else if (t.siz == 2) v = (byteAt(row + x*2) << 8) | byteAt(row + x*2 + 1);
    else return rgba32(byteAt(row + x*4), byteAt(row + x*4 + 1), byteAt(row + x*4 + 2), byteAt(row + x*4 + 3));
    switch (t.fmt) {
        case 2:  // CI4 / CI8 con paleta RGBA16
            return from5551(g_tlut[(t.siz == 0 ? t.palette * 16u + v : v) & 255u]);
        case 3: {  // IA4 / IA8 / IA16
            if (t.siz == 0) { uint32_t i = (v >> 1) * 255u / 7u; return rgba32(i, i, i, (v & 1u) ? 255u : 0u); }
            if (t.siz == 1) { uint32_t i = (v >> 4) * 17u; return rgba32(i, i, i, (v & 15u) * 17u); }
            return rgba32(v >> 8, v >> 8, v >> 8, v & 255u);
        }
        case 4: { uint32_t i = (t.siz == 0) ? v * 17u : (v & 255u); return rgba32(i, i, i, i); }  // I4 / I8
        default:  // RGBA16
            if (t.siz == 2) return from5551((uint16_t)v);
            { uint32_t i = (t.siz == 0) ? v * 17u : v; return rgba32(i, i, i, i); }
    }
}

// Devuelve indice+1 de la textura del tile activo, decodificandola solo si su contenido no esta en cache
static int resolveTexture() {
    const TileDesc& t = g_tiles[g_texTile];
    int tw = ((int)t.lrs - (int)t.uls) / 4 + 1, th = ((int)t.lrt - (int)t.ult) / 4 + 1;
    uint8_t ws = 2, wt = 2;
    int w = texAxis(std::max(tw, 1), t.masks, t.cms, ws), h = texAxis(std::max(th, 1), t.maskt, t.cmt, wt);
    w = std::min(std::max(w, 1), 1024); h = std::min(std::max(h, 1), 1024);
    uint32_t rowBytes = (((uint32_t)w << t.siz) + 1u) >> 1;
    uint32_t stride = t.line * (t.siz == 3 ? 16u : 8u);
    if (stride == 0) stride = (rowBytes + 7u) & ~7u;
    if (w * h > 128 * 128) h = std::max(1, std::min(h, (int)(4096u / std::max(1u, stride))));  // no cabe en TMEM
    g_texW = (float)w; g_texH = (float)h;

    uint64_t key = 1469598103934665603ull;
    auto mix = [&key](uint32_t v) { key ^= v; key *= 1099511628211ull; };
    mix(t.fmt); mix(t.siz); mix((uint32_t)w); mix((uint32_t)h); mix(ws); mix(wt);
    for (int y = 0; !(y >= h); ++y)
        for (uint32_t x = 0; !(x >= rowBytes); ++x) mix(g_tmem[(t.tmem * 8u + y * stride + x) & 4095u]);
    if (t.fmt == 2) {
        uint32_t first = (t.siz == 0) ? t.palette * 16u : 0u, n = (t.siz == 0) ? 16u : 256u;
        for (uint32_t i = 0; !(i >= n); ++i) mix(g_tlut[(first + i) & 255u]);
    }
    auto hit = g_texCache.find(key);
    if (hit != g_texCache.end()) return hit->second;

    TexImage img{ w, h, ws, wt, std::vector<uint32_t>((size_t)w * h) };
    for (int y = 0; !(y >= h); ++y)
        for (int x = 0; !(x >= w); ++x) img.rgba[(size_t)y * w + x] = decodeTexel(t, t.tmem * 8u + y * stride, x);
    int id;
    { std::lock_guard<std::mutex> lk(g_triMutex); g_textures.push_back(std::move(img)); id = (int)g_textures.size(); }
    g_texCache[key] = id;
    if (!(id > 24)) RCP_LOGI("RCP TEX #%d fmt=%u siz=%u %dx%d wrap=%u/%u tmem=0x%03X", id, t.fmt, t.siz, w, h, ws, wt, t.tmem * 8u);
    return id;
}

static bool combinerUsesTexel(uint32_t c0, uint32_t c1) {
    auto tx = [](uint32_t s) { return s == 1u || s == 2u; };
    uint32_t a = (c0>>20)&15u, c = (c0>>15)&31u, b = (c1>>28)&15u, d = (c1>>15)&7u;
    uint32_t aa = (c0>>12)&7u, ac = (c0>>9)&7u, ab = (c1>>12)&7u, ad = (c1>>9)&7u;
    return tx(a) || tx(b) || tx(d) || tx(c) || c == 8u || c == 9u || tx(aa) || tx(ab) || tx(ac) || tx(ad);
}

// El combinador lee la fuente `src` (la entrada C de color puede leer ademas su alfa, `mulAlpha`)
static bool combinerUses(uint32_t c0, uint32_t c1, uint32_t src, uint32_t mulAlpha) {
    const uint32_t a = (c0>>20)&15u, c = (c0>>15)&31u, b = (c1>>28)&15u, d = (c1>>15)&7u;
    const uint32_t aa = (c0>>12)&7u, ac = (c0>>9)&7u, ab = (c1>>12)&7u, ad = (c1>>9)&7u;
    return a == src || b == src || c == src || c == mulAlpha || d == src || aa == src || ab == src || ac == src || ad == src;
}

static void appendVerts(FrameBuild& f, const DrawState& st, const GlVertex* v, int n) {
    if (f.batches.empty() || !(f.batches.back().st == st))
        f.batches.push_back({ (GLint)f.verts.size(), 0, st });
    f.verts.insert(f.verts.end(), v, v + n);
    f.batches.back().count += n;
}

static void pushTri(FrameBuild& f, int i0, int i1, int i2) {
    if (!(i0>=0) || i0>=64 || !(i1>=0) || i1>=64 || !(i2>=0) || i2>=64) return;
    uint32_t cullFront = g_f3dex2 ? 0x0200u : 0x1000u, cullBack = g_f3dex2 ? 0x0400u : 0x2000u;
    uint8_t cull = (uint8_t)(((g_geomMode & cullFront) ? 1 : 0) | ((g_geomMode & cullBack) ? 2 : 0));
    if (cull) g_stats.cullTris++;
    if (cull == 3) return;
    const bool geoZ = (g_geomMode & GEO_ZBUFFER) != 0;
    DrawState st{};
    st.cc0 = g_cc0; st.cc1 = g_cc1; st.prim = g_primColor; st.env = g_envColor; st.cull = cull;
    st.depthTest = geoZ && (g_otherL & 0x30u);              // Z_CMP | Z_UPD
    st.depthCmp = (g_otherL & 0x10u) != 0;
    st.depthWrite = geoZ && (g_otherL & 0x20u);
    st.blend = (g_otherL & 0x4000u) != 0;                   // FORCE_BL (superficies translucidas)
    st.alphaTest = !st.blend && (g_otherL & 0x1000u) != 0;  // CVG_X_ALPHA (recortes)
    // Normalizar lo que no influye en el dibujo para que los triangulos vecinos compartan lote
    if (!st.depthTest) st.depthCmp = st.depthWrite = 0;
    if (!combinerUses(g_cc0, g_cc1, 3u, 10u)) st.prim = 0;
    if (!combinerUses(g_cc0, g_cc1, 5u, 12u)) st.env = 0;
    if (st.depthTest) g_stats.zbTris++;
    GlVertex v[3] = { g_vtxBuf[i0], g_vtxBuf[i1], g_vtxBuf[i2] };
    if (g_texOn && combinerUsesTexel(g_cc0, g_cc1)) {
        if (g_texDirty) { g_curTex = resolveTexture(); g_texDirty = false; }
        st.tex = g_curTex; g_stats.texTris++;
        const TileDesc& t = g_tiles[g_texTile];
        auto shiftScale = [](int s) { return s == 0 ? 1.f : (s <= 10 ? 1.f / (float)(1 << s) : (float)(1 << (16 - s))); };
        const float ss = shiftScale(t.shifts), st2 = shiftScale(t.shiftt);
        for (GlVertex& q : v) {  // texeles -> [0,1]; +0.5 por el filtrado bilineal
            q.u = (q.u * ss - t.uls / 4.f + 0.5f) / g_texW;
            q.v = (q.v * st2 - t.ult / 4.f + 0.5f) / g_texH;
        }
    }
    appendVerts(f, st, v, 3);
}

extern "C" void rcp_hle_submit_task(const uint8_t* rdram, size_t rdramSize) {
    std::lock_guard<std::mutex> parseLock(g_parseMutex);
    if (!rdram || !(rdramSize >= 0x00800000u) || rcp_hle_read_dmem(0xFC0u) != 1u) return;
    uint32_t rawDl = rcp_hle_read_dmem(0xFF0u), dlAddr = resolveAddr(rawDl);
    if (dlAddr == 0 || dlAddr + 8 >= 0x00800000u) return;
    PerfScope perfSubmit(g_perfSubmitNs); ++g_perfTasks;
    uint32_t uc = resolveAddr(rcp_hle_read_dmem(0xFD8u)); bool f2 = false;
    if (uc > 0 && !(uc + 64 >= 0x00800000u)) {
        char sig[65] = {0}; for (int i=0;!(i>=64);++i) { uint8_t c=rdByte(rdram,uc+i); sig[i]=(c>=32&&!(c>=127))?(char)c:' '; }
        if (std::strstr(sig, "F3DEX2") || std::strstr(sig, "F3DZEX")) f2 = true;
    }
    setIdentity(g_projMtx); setIdentity(g_mvStack[0]); g_mvTop = 0; updateMvp();
    g_primColor = g_envColor = 0xFFFFFFFFu; g_cc0 = CC_SHADE0; g_cc1 = CC_SHADE1; g_otherL = 0;
    g_texTile = 0; g_texDirty = true; g_curTex = 0;
    if (!(g_texCache.size() < MAX_TEXTURES)) {  // vaciar la cache solo entre cuadros
        std::lock_guard<std::mutex> lk(g_triMutex); g_textures.clear(); g_texCache.clear(); ++g_texGen;
    }
    g_f3dex2 = f2; g_geomMode = 0; g_texOn = false; g_texScaleS = g_texScaleT = 1.f;
    g_numDirLights = 1; g_colorImg = g_depthImg = 0; g_stats = {};
    FrameBuild frame; frame.verts.reserve(8192);
    uint32_t stk[18] = {0}; int sp = 0, steps = 0; uint32_t pc = dlAddr;
    while (!(pc + 8 > 0x00800000u) && !(steps++ >= 32768)) {
        uint32_t w0 = rdBE32(rdram, pc), w1 = rdBE32(rdram, pc+4); pc += 8; uint8_t op = (uint8_t)(w0 >> 24);
        if (f2) {
            if (op == 0xDFu) { if (sp > 0) { pc = stk[--sp]; continue; } break; }
            else if (op == 0xDEu) { uint32_t t = resolveAddr(w1); bool call = ((w0>>16)&0xFFu)==0; if (!(t>0&&!(t>=0x00800000u))) { if (call) continue; break; } if (call && !(sp>=18)) stk[sp++]=pc; pc=t; }
            else if (op == 0xDBu && ((w0>>16)&0xFFu)==6) { uint32_t s=(w0&0xFFFFu)/4u; if (!(s>=16)) g_segments[s]=w1&0x00FFFFFFu; }
            else if (op == 0xDAu) applyMatrixCmd(rdram, resolveAddr(w1), (uint8_t)(w0&0xFFu), true);
            else if (op == 0xD8u) { g_mvTop = std::max(0, g_mvTop - (int)(w1/64u)); updateMvp(); }
            else if (op == 0x01u) { uint32_t n=(w0>>12)&0xFFu; loadVertices(rdram, resolveAddr(w1), ((w0&0xFFu)/2u)-n, n); }
            else if (op == 0x05u) pushTri(frame, ((w0>>16)&0xFFu)/2, ((w0>>8)&0xFFu)/2, (w0&0xFFu)/2);
            else if (op == 0x06u) { pushTri(frame, ((w0>>16)&0xFFu)/2, ((w0>>8)&0xFFu)/2, (w0&0xFFu)/2); pushTri(frame, ((w1>>16)&0xFFu)/2, ((w1>>8)&0xFFu)/2, (w1&0xFFu)/2); }
            else if (op == 0xD9u) g_geomMode = (g_geomMode & (w0 & 0x00FFFFFFu)) | w1;
            else if (op == 0xD7u) { g_texOn = ((w0>>1)&0x7Fu) != 0; g_texTile = (w0>>8)&7u; g_texDirty = true; g_texScaleS = (w1>>16)/65536.f; g_texScaleT = (w1&0xFFFFu)/65536.f; }
            else if (op == 0xE2u) { uint32_t len = (w0&0xFFu)+1u; int sft = 32 - (int)((w0>>8)&0xFFu) - (int)len;  // G_SETOTHERMODE_L
                if (sft >= 0 && len < 32u) { uint32_t m = ((1u<<len)-1u) << sft; g_otherL = (g_otherL & ~m) | (w1 & m); } }
            else if (op == 0xDCu && (w0&0xFFu)==10u) { int off = (int)(((w0>>8)&0xFFu)*8u); loadLight(rdram, resolveAddr(w1), off/24 - 2); }
            else if (op == 0xDBu && ((w0>>16)&0xFFu)==2u) g_numDirLights = std::min((int)(w1/24u), 7);
        } else {
            if (op == 0xB8u) { if (sp > 0) { pc = stk[--sp]; continue; } break; }
            else if (op == 0x06u) { uint32_t t = resolveAddr(w1); bool call = ((w0>>16)&0xFFu)==0; if (!(t>0&&!(t>=0x00800000u))) { if (call) continue; break; } if (call && !(sp>=18)) stk[sp++]=pc; pc=t; }
            else if (op == 0xBCu && (w0&0xFFu)==6) { uint32_t s=((w0>>8)&0xFFFFu)/4u; if (!(s>=16)) g_segments[s]=w1&0x00FFFFFFu; }
            else if (op == 0x01u) applyMatrixCmd(rdram, resolveAddr(w1), (uint8_t)((w0>>16)&0xFFu), false);
            else if (op == 0xBDu) { if (g_mvTop > 0) { g_mvTop--; updateMvp(); } }
            else if (op == 0x04u) loadVertices(rdram, resolveAddr(w1), (w0>>16)&0x0Fu, ((w0>>20)&0x0Fu)+1u);
            else if (op == 0xBFu) pushTri(frame, ((w1>>16)&0xFFu)/10, ((w1>>8)&0xFFu)/10, (w1&0xFFu)/10);
            else if (op == 0xB7u) g_geomMode |= w1;    // G_SETGEOMETRYMODE
            else if (op == 0xB6u) g_geomMode &= ~w1;   // G_CLEARGEOMETRYMODE
            else if (op == 0xBBu) { g_texOn = (w0&0xFFu) != 0; g_texTile = (w0>>8)&7u; g_texDirty = true; g_texScaleS = (w1>>16)/65536.f; g_texScaleT = (w1&0xFFFFu)/65536.f; }  // G_TEXTURE
            else if (op == 0xB9u) { uint32_t sft = (w0>>8)&0xFFu, len = w0&0xFFu;  // G_SETOTHERMODE_L (render mode)
                if (sft < 32u && len > 0u && !(len > 32u)) { uint32_t m = (len >= 32u ? 0xFFFFFFFFu : ((1u<<len)-1u)) << sft; g_otherL = (g_otherL & ~m) | (w1 & m); } }
            else if (op == 0x03u) { uint32_t idx = (w0>>16)&0xFFu; if (idx>=0x86u && !(idx>0x94u)) loadLight(rdram, resolveAddr(w1), (int)(idx-0x86u)/2); }  // G_MOVEMEM G_MV_Ln
            else if (op == 0xBCu && (w0&0xFFu)==2u) g_numDirLights = std::max(0, std::min((int)((w1 - 0x80000000u)/32u) - 1, 7));  // G_MW_NUMLIGHT
        }
        if (op == 0xFAu) g_primColor = w1;                        // G_SETPRIMCOLOR (RGBA)
        else if (op == 0xFBu) g_envColor = w1;                    // G_SETENVCOLOR
        else if (op == 0xFCu) { g_cc0 = w0 & 0x00FFFFFFu; g_cc1 = w1; }  // G_SETCOMBINE
        else if (op == 0xEFu) g_otherL = w1;                      // G_RDPSETOTHERMODE
        else if (op == 0xFDu) { g_timgSiz = (w0>>19)&3u; g_timgWidth = (w0&0xFFFu)+1u; g_timgAddr = resolveAddr(w1); }  // G_SETTIMG
        else if (op == 0xF5u) setTile(w0, w1);                    // G_SETTILE
        else if (op == 0xF2u) setTileSize(w0, w1);                // G_SETTILESIZE
        else if (op == 0xF3u) loadBlock(rdram, w0, w1);           // G_LOADBLOCK
        else if (op == 0xF4u) loadTile(rdram, w0, w1);            // G_LOADTILE
        else if (op == 0xF0u) loadTlut(rdram, w1);                // G_LOADTLUT
        else if (op == 0xF7u) { uint16_t c=(uint16_t)(w1&0xFFFFu); g_fillR=((c>>11)&0x1F)/31.f; g_fillG=((c>>6)&0x1F)/31.f; g_fillB=((c>>1)&0x1F)/31.f; }
        else if (op == 0xFFu) g_colorImg = resolveAddr(w1);  // G_SETCIMG
        else if (op == 0xFEu) g_depthImg = resolveAddr(w1);  // G_SETZIMG
        else if (op == 0xF6u) {
            // Un FILLRECT sobre el Z-buffer es el borrado de profundidad: lo hace glClear, no se dibuja
            if (g_depthImg != 0 && g_colorImg == g_depthImg) { g_stats.zClears++; continue; }
            g_stats.rects++;
            float x1=((w0>>12)&0xFFFu)/4.f, y1=(w0&0xFFFu)/4.f, x0=((w1>>12)&0xFFFu)/4.f, y0=(w1&0xFFFu)/4.f;
            float nx0=(x0/160.f)-1.f, ny0=1.f-(y0/120.f), nx1=(x1/160.f)-1.f, ny1=1.f-(y1/120.f);
            const GlVertex q00 = {nx0,ny0,0.f,1.f,g_fillR,g_fillG,g_fillB,1.f,0.f,0.f}, q10 = {nx1,ny0,0.f,1.f,g_fillR,g_fillG,g_fillB,1.f,0.f,0.f};
            const GlVertex q01 = {nx0,ny1,0.f,1.f,g_fillR,g_fillG,g_fillB,1.f,0.f,0.f}, q11 = {nx1,ny1,0.f,1.f,g_fillR,g_fillG,g_fillB,1.f,0.f,0.f};
            const GlVertex quad[6] = { q00, q10, q01, q10, q11, q01 };
            DrawState fill{}; fill.cc0 = CC_SHADE0; fill.cc1 = CC_SHADE1;
            appendVerts(frame, fill, quad, 6);  // sin textura, profundidad ni culling
        }
    }
    if (!frame.verts.empty()) {
        size_t nTris = frame.verts.size() / 3, nBatches = frame.batches.size();
        {
            std::lock_guard<std::mutex> lk(g_triMutex);
            g_submittedTris = std::move(frame.verts); g_submittedBatches = std::move(frame.batches); g_submittedGen = g_texGen; ++g_submitSeq;
        }
        g_frameCv.notify_one();
        uint32_t dc = ++g_drawCalls;
        static size_t s_maxTris = 0; bool newMax = nTris > s_maxTris; if (newMax) s_maxTris = nTris;
        if (!(dc > 5) || (dc % 120 == 0) || newMax)
            RCP_LOGI("RCP Frame #%u (%s): dl=0x%08X tris=%zu batches=%zu vtx=%u lit=%u mtx=%u zbTris=%u cullTris=%u texTris=%u rects=%u zclr=%u textures=%zu%s",
                     dc, f2?"F3DEX2":"Fast3D", rawDl, nTris, nBatches, g_stats.vtx, g_stats.litVtx, g_stats.mtx,
                     g_stats.zbTris, g_stats.cullTris, g_stats.texTris, g_stats.rects, g_stats.zClears, g_texCache.size(), newMax ? " [max]" : "");
    }
}

extern "C" void rcp_hle_render_gl(int viewportW, int viewportH) {
    static std::vector<DrawBatch> s_batches;  // copia propia del hilo GL
    static std::vector<GLuint> s_glTex;       // textura GL por indice de g_textures
    static uint32_t s_uploadedSeq = 0, s_texGen = 0;
    static GLsizeiptr s_vboCap = 0;
    static GLuint s_whiteTex = 0;
    static GLint uTex = -1, uCc = -1, uAc = -1, uPrim = -1, uEnv = -1, uAlphaTest = -1;
    if (g_rcpProg && !glIsProgram(g_rcpProg)) {  // contexto EGL recreado: los objetos anteriores ya no existen
        g_rcpProg = g_rcpVao = g_rcpVbo = 0; s_vboCap = 0; s_uploadedSeq = 0; s_batches.clear(); s_glTex.clear(); s_whiteTex = 0;
    }
    GLint prevVao = 0; glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &prevVao);
    if (!g_rcpProg) {
        const char* vs = "#version 300 es\nlayout(location=0)in vec4 aP;layout(location=1)in vec4 aC;layout(location=2)in vec2 aUV;out vec4 vC;out highp vec2 vUV;void main(){vC=aC;vUV=aUV;gl_Position=aP;}\n";
        // Combinador de color RDP en un ciclo: (A - B) * C + D
        const char* fs = R"(#version 300 es
precision mediump float;
in vec4 vC; in highp vec2 vUV; out vec4 fC;
uniform sampler2D uTex; uniform ivec4 uCc; uniform ivec4 uAc; uniform vec4 uPrim; uniform vec4 uEnv; uniform int uAlphaTest;
vec4 t;
vec3 src(int i){ if(i==1||i==2) return t.rgb; if(i==3) return uPrim.rgb; if(i==4) return vC.rgb; if(i==5) return uEnv.rgb; return vec3(0.0); }
vec3 mulSrc(int i){ if(i<6) return src(i); if(i==8||i==9) return vec3(t.a); if(i==10) return vec3(uPrim.a); if(i==11) return vec3(vC.a); if(i==12) return vec3(uEnv.a); return vec3(0.0); }
float asrc(int i){ if(i==1||i==2) return t.a; if(i==3) return uPrim.a; if(i==4) return vC.a; if(i==5) return uEnv.a; if(i==6) return 1.0; return 0.0; }
void main(){
  t = texture(uTex, vUV);
  vec3 a = uCc.x==6 ? vec3(1.0) : (uCc.x<6 ? src(uCc.x) : vec3(0.0));
  vec3 b = uCc.y<6 ? src(uCc.y) : vec3(0.0);
  vec3 c = mulSrc(uCc.z);
  vec3 d = uCc.w==6 ? vec3(1.0) : (uCc.w<6 ? src(uCc.w) : vec3(0.0));
  float ac = (uAc.z==0||uAc.z==6) ? 0.0 : asrc(uAc.z);
  vec4 col = clamp(vec4((a-b)*c+d, (asrc(uAc.x)-asrc(uAc.y))*ac+asrc(uAc.w)), 0.0, 1.0);
  if(uAlphaTest==1 && col.a<0.5) discard;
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
        uPrim = glGetUniformLocation(g_rcpProg, "uPrim"); uEnv = glGetUniformLocation(g_rcpProg, "uEnv"); uAlphaTest = glGetUniformLocation(g_rcpProg, "uAlphaTest");
        glGenVertexArrays(1, &g_rcpVao); glGenBuffers(1, &g_rcpVbo);
        glBindVertexArray(g_rcpVao); glBindBuffer(GL_ARRAY_BUFFER, g_rcpVbo);
        glEnableVertexAttribArray(0); glVertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, sizeof(GlVertex), (void*)0);
        glEnableVertexAttribArray(1); glVertexAttribPointer(1, 4, GL_FLOAT, GL_FALSE, sizeof(GlVertex), (void*)(4 * sizeof(float)));
        glEnableVertexAttribArray(2); glVertexAttribPointer(2, 2, GL_FLOAT, GL_FALSE, sizeof(GlVertex), (void*)(8 * sizeof(float)));
        const uint32_t white = 0xFFFFFFFFu;
        glActiveTexture(GL_TEXTURE0);
        glGenTextures(1, &s_whiteTex); glBindTexture(GL_TEXTURE_2D, s_whiteTex);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, &white);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glUseProgram(g_rcpProg); glUniform1i(uTex, 0);
        GLint linked = 0, depthBits = 0; glGetProgramiv(g_rcpProg, GL_LINK_STATUS, &linked); glGetIntegerv(GL_DEPTH_BITS, &depthBits);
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
            s_batches = g_submittedBatches; s_uploadedSeq = g_submitSeq;
            if (s_texGen != g_submittedGen) {  // la cache del parser se vacio
                for (GLuint id : s_glTex) if (id) glDeleteTextures(1, &id);
                s_glTex.clear(); s_texGen = g_submittedGen;
            }
            // Subir a GL las texturas nuevas que usa este cuadro
            size_t uploaded = 0;
            for (const DrawBatch& b : s_batches) {
                int idx = b.st.tex - 1;
                if (idx < 0 || s_texGen != g_texGen || !((size_t)idx < g_textures.size())) continue;
                if (s_glTex.size() <= (size_t)idx) s_glTex.resize((size_t)idx + 1, 0);
                if (s_glTex[idx]) continue;
                const TexImage& im = g_textures[idx];
                auto wrap = [](uint8_t w) { return w == 0 ? GL_REPEAT : (w == 1 ? GL_MIRRORED_REPEAT : GL_CLAMP_TO_EDGE); };
                glGenTextures(1, &s_glTex[idx]); glBindTexture(GL_TEXTURE_2D, s_glTex[idx]);
                glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, im.w, im.h, 0, GL_RGBA, GL_UNSIGNED_BYTE, im.rgba.data());
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, wrap(im.wrapS)); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, wrap(im.wrapT));
                uploaded++;
            }
            static uint32_t s_logged = 0;
            if (uploaded && s_logged < 12) { ++s_logged; RCP_LOGI("RCP GL: %zu texturas subidas (indices %zu) glError=0x%X", uploaded, s_glTex.size(), glGetError()); }
        }
    }
    if (s_batches.empty()) { glBindVertexArray((GLuint)prevVao); glBindBuffer(GL_ARRAY_BUFFER, 0); return; }
    float asp = (float)viewportW / (float)viewportH, tAsp = 4.f / 3.f;
    int vw = (asp > tAsp) ? (int)(viewportH * tAsp) : viewportW, vh = (asp > tAsp) ? viewportH : (int)(viewportW / tAsp);
    glViewport((viewportW - vw) / 2, (viewportH - vh) / 2, vw, vh);
    glUseProgram(g_rcpProg);
    glDepthMask(GL_TRUE); glClearDepthf(1.f); glClear(GL_DEPTH_BUFFER_BIT);
    glFrontFace(GL_CCW); glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    auto color = [](GLint loc, uint32_t c) { glUniform4f(loc, ((c>>24)&255u)/255.f, ((c>>16)&255u)/255.f, ((c>>8)&255u)/255.f, (c&255u)/255.f); };
    // Solo se cambia en GL lo que difiere del lote anterior
    const DrawState* prev = nullptr;
    GLuint boundTex = ~0u;
    for (const DrawBatch& b : s_batches) {
        const DrawState& s = b.st;
        if (!prev || s.depthTest != prev->depthTest) { if (s.depthTest) glEnable(GL_DEPTH_TEST); else glDisable(GL_DEPTH_TEST); }
        if (!prev || s.depthCmp != prev->depthCmp) glDepthFunc(s.depthCmp ? GL_LEQUAL : GL_ALWAYS);
        if (!prev || s.depthWrite != prev->depthWrite) glDepthMask(s.depthWrite ? GL_TRUE : GL_FALSE);
        if (!prev || s.cull != prev->cull) { if (s.cull) { glEnable(GL_CULL_FACE); glCullFace(s.cull == 1 ? GL_FRONT : GL_BACK); } else glDisable(GL_CULL_FACE); }
        if (!prev || s.blend != prev->blend) { if (s.blend) glEnable(GL_BLEND); else glDisable(GL_BLEND); }
        if (!prev || s.cc0 != prev->cc0 || s.cc1 != prev->cc1) {
            glUniform4i(uCc, (s.cc0>>20)&15, (s.cc1>>28)&15, (s.cc0>>15)&31, (s.cc1>>15)&7);
            glUniform4i(uAc, (s.cc0>>12)&7, (s.cc1>>12)&7, (s.cc0>>9)&7, (s.cc1>>9)&7);
        }
        if (!prev || s.prim != prev->prim) color(uPrim, s.prim);
        if (!prev || s.env != prev->env) color(uEnv, s.env);
        if (!prev || s.alphaTest != prev->alphaTest) glUniform1i(uAlphaTest, s.alphaTest);
        const int idx = s.tex - 1;
        const GLuint tex = (idx >= 0 && (size_t)idx < s_glTex.size() && s_glTex[idx]) ? s_glTex[idx] : s_whiteTex;
        if (tex != boundTex) { glBindTexture(GL_TEXTURE_2D, tex); boundTex = tex; }
        glDrawArrays(GL_TRIANGLES, b.first, b.count);
        prev = &s;
    }
    ++g_perfRenders; g_perfGlDraws += (uint32_t)s_batches.size();
    // Restaurar estado para el HUD tactil que dibuja main.cpp a continuacion
    glDisable(GL_DEPTH_TEST); glDisable(GL_CULL_FACE); glDisable(GL_BLEND); glDepthMask(GL_TRUE);
    glBindTexture(GL_TEXTURE_2D, 0);
    glBindVertexArray((GLuint)prevVao); glBindBuffer(GL_ARRAY_BUFFER, 0);
    glViewport(0, 0, viewportW, viewportH);
}
