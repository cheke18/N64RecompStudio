#include "rcp_hle.h"
#include <GLES3/gl3.h>
#include <android/log.h>
#include <cstring>
#include <cmath>
#include <vector>
#include <mutex>
#include <atomic>
#include <algorithm>

#define RCP_LOGI(...) __android_log_print(ANDROID_LOG_INFO, "N64RecompPort", __VA_ARGS__)

// x,y,z,w en espacio de recorte (MVP ya aplicada); u,v en texeles.
struct GlVertex { float x, y, z, w, r, g, b, a, u, v; };
// cull: bit0 = CULL_FRONT, bit1 = CULL_BACK
struct DrawBatch { GLint first; GLsizei count; bool depth; uint8_t cull; };
struct RspLight { float r, g, b, x, y, z; };
struct FrameBuild { std::vector<GlVertex> verts; std::vector<DrawBatch> batches; };
struct FrameStats { uint32_t vtx, litVtx, mtx, zbTris, cullTris, texTris, rects, zClears; };

// Bits de geometry mode comunes a Fast3D y F3DEX2 (los de culling cambian segun ucode)
static const uint32_t GEO_ZBUFFER = 0x00000001u, GEO_LIGHTING = 0x00020000u;

static std::vector<uint8_t> g_dmem(4096, 0);
static std::vector<uint32_t> g_segments(16, 0);
static std::vector<GlVertex> g_vtxBuf(64);
static float g_projMtx[16], g_mvStack[16][16], g_mvp[16];
static int g_mvTop = 0;
static float g_fillR = 0.f, g_fillG = 0.f, g_fillB = 0.f;
static float g_primR = 1.f, g_primG = 1.f, g_primB = 1.f, g_primA = 1.f;
static uint32_t g_geomMode = 0;
static bool g_f3dex2 = false, g_texOn = false;
static float g_texScaleS = 1.f, g_texScaleT = 1.f;
static RspLight g_lights[8];
static int g_numDirLights = 1;
static uint32_t g_colorImg = 0, g_depthImg = 0;
static FrameStats g_stats{};
static std::mutex g_parseMutex;  // el parser se invoca desde el hilo CPU y desde el bucle principal
static std::mutex g_triMutex;
static std::vector<GlVertex> g_submittedTris;
static std::vector<DrawBatch> g_submittedBatches;
static uint32_t g_submitSeq = 0;
static std::atomic<uint32_t> g_drawCalls{ 0 };
static GLuint g_rcpProg = 0, g_rcpVao = 0, g_rcpVbo = 0;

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
        g_vtxBuf[v0+i] = { cx, cy, cz, cw, cr*g_primR, cg*g_primG, cb*g_primB, (rdByte(r,vp+15)/255.f)*g_primA, tu, tv };
    }
}

static void loadLight(const uint8_t* r, uint32_t a, int slot) {
    if (slot < 0 || slot >= 8 || a == 0 || a + 16 > 0x00800000u) return;
    g_lights[slot] = { rdByte(r,a)/255.f, rdByte(r,a+1)/255.f, rdByte(r,a+2)/255.f,
                       (float)(int8_t)rdByte(r,a+8), (float)(int8_t)rdByte(r,a+9), (float)(int8_t)rdByte(r,a+10) };
}

static void appendVerts(FrameBuild& f, bool depth, uint8_t cull, const GlVertex* v, int n) {
    if (f.batches.empty() || f.batches.back().depth != depth || f.batches.back().cull != cull)
        f.batches.push_back({ (GLint)f.verts.size(), 0, depth, cull });
    f.verts.insert(f.verts.end(), v, v + n);
    f.batches.back().count += n;
}

static void pushTri(FrameBuild& f, int i0, int i1, int i2) {
    if (!(i0>=0) || i0>=64 || !(i1>=0) || i1>=64 || !(i2>=0) || i2>=64) return;
    uint32_t cullFront = g_f3dex2 ? 0x0200u : 0x1000u, cullBack = g_f3dex2 ? 0x0400u : 0x2000u;
    uint8_t cull = (uint8_t)(((g_geomMode & cullFront) ? 1 : 0) | ((g_geomMode & cullBack) ? 2 : 0));
    if (cull) g_stats.cullTris++;
    if (cull == 3) return;
    bool depth = (g_geomMode & GEO_ZBUFFER) != 0;
    if (depth) g_stats.zbTris++;
    if (g_texOn) g_stats.texTris++;
    GlVertex v[3] = { g_vtxBuf[i0], g_vtxBuf[i1], g_vtxBuf[i2] };
    appendVerts(f, depth, cull, v, 3);
}

extern "C" void rcp_hle_submit_task(const uint8_t* rdram, size_t rdramSize) {
    std::lock_guard<std::mutex> parseLock(g_parseMutex);
    if (!rdram || !(rdramSize >= 0x00800000u) || rcp_hle_read_dmem(0xFC0u) != 1u) return;
    uint32_t rawDl = rcp_hle_read_dmem(0xFF0u), dlAddr = resolveAddr(rawDl);
    if (dlAddr == 0 || dlAddr + 8 >= 0x00800000u) return;
    uint32_t uc = resolveAddr(rcp_hle_read_dmem(0xFD8u)); bool f2 = false;
    if (uc > 0 && !(uc + 64 >= 0x00800000u)) {
        char sig[65] = {0}; for (int i=0;!(i>=64);++i) { uint8_t c=rdByte(rdram,uc+i); sig[i]=(c>=32&&!(c>=127))?(char)c:' '; }
        if (std::strstr(sig, "F3DEX2") || std::strstr(sig, "F3DZEX")) f2 = true;
    }
    setIdentity(g_projMtx); setIdentity(g_mvStack[0]); g_mvTop = 0; updateMvp();
    g_primR = g_primG = g_primB = g_primA = 1.f;
    g_f3dex2 = f2; g_geomMode = 0; g_texOn = false; g_texScaleS = g_texScaleT = 1.f;
    g_numDirLights = 1; g_colorImg = g_depthImg = 0; g_stats = {};
    FrameBuild frame; frame.verts.reserve(8192);
    uint32_t stk[18] = {0}; int sp = 0, steps = 0; uint32_t pc = dlAddr;
    while (!(pc + 8 > 0x00800000u) && !(steps++ >= 32768)) {
        uint32_t w0 = rdBE32(rdram, pc), w1 = rdBE32(rdram, pc+4); pc += 8; uint8_t op = (uint8_t)(w0 >> 24);
        if (f2) {
            if (op == 0xDFu) { if (sp > 0) { pc = stk[--sp]; continue; } break; }
            else if (op == 0xDEu) { uint32_t t = resolveAddr(w1); if (((w0>>16)&0xFFu)==0 && !(sp>=18)) stk[sp++]=pc; if (t>0&&!(t>=0x00800000u)) pc=t; else break; }
            else if (op == 0xDBu && ((w0>>16)&0xFFu)==6) { uint32_t s=(w0&0xFFFFu)/4u; if (!(s>=16)) g_segments[s]=w1&0x00FFFFFFu; }
            else if (op == 0xDAu) applyMatrixCmd(rdram, resolveAddr(w1), (uint8_t)(w0&0xFFu), true);
            else if (op == 0xD8u) { g_mvTop = std::max(0, g_mvTop - (int)(w1/64u)); updateMvp(); }
            else if (op == 0x01u) { uint32_t n=(w0>>12)&0xFFu; loadVertices(rdram, resolveAddr(w1), ((w0&0xFFu)/2u)-n, n); }
            else if (op == 0x05u) pushTri(frame, ((w0>>16)&0xFFu)/2, ((w0>>8)&0xFFu)/2, (w0&0xFFu)/2);
            else if (op == 0x06u) { pushTri(frame, ((w0>>16)&0xFFu)/2, ((w0>>8)&0xFFu)/2, (w0&0xFFu)/2); pushTri(frame, ((w1>>16)&0xFFu)/2, ((w1>>8)&0xFFu)/2, (w1&0xFFu)/2); }
            else if (op == 0xD9u) g_geomMode = (g_geomMode & (w0 & 0x00FFFFFFu)) | w1;
            else if (op == 0xD7u) { g_texOn = ((w0>>1)&0x7Fu) != 0; g_texScaleS = (w1>>16)/65536.f; g_texScaleT = (w1&0xFFFFu)/65536.f; }
            else if (op == 0xDCu && (w0&0xFFu)==10u) { int off = (int)(((w0>>8)&0xFFu)*8u); loadLight(rdram, resolveAddr(w1), off/24 - 2); }
            else if (op == 0xDBu && ((w0>>16)&0xFFu)==2u) g_numDirLights = std::min((int)(w1/24u), 7);
        } else {
            if (op == 0xB8u) { if (sp > 0) { pc = stk[--sp]; continue; } break; }
            else if (op == 0x06u) { uint32_t t = resolveAddr(w1); if (((w0>>16)&0xFFu)==0 && !(sp>=18)) stk[sp++]=pc; if (t>0&&!(t>=0x00800000u)) pc=t; else break; }
            else if (op == 0xBCu && (w0&0xFFu)==6) { uint32_t s=((w0>>8)&0xFFFFu)/4u; if (!(s>=16)) g_segments[s]=w1&0x00FFFFFFu; }
            else if (op == 0x01u) applyMatrixCmd(rdram, resolveAddr(w1), (uint8_t)((w0>>16)&0xFFu), false);
            else if (op == 0xBDu) { if (g_mvTop > 0) { g_mvTop--; updateMvp(); } }
            else if (op == 0x04u) loadVertices(rdram, resolveAddr(w1), (w0>>16)&0x0Fu, ((w0>>20)&0x0Fu)+1u);
            else if (op == 0xBFu) pushTri(frame, ((w1>>16)&0xFFu)/10, ((w1>>8)&0xFFu)/10, (w1&0xFFu)/10);
            else if (op == 0xB7u) g_geomMode |= w1;    // G_SETGEOMETRYMODE
            else if (op == 0xB6u) g_geomMode &= ~w1;   // G_CLEARGEOMETRYMODE
            else if (op == 0xBBu) { g_texOn = (w0&0xFFu) != 0; g_texScaleS = (w1>>16)/65536.f; g_texScaleT = (w1&0xFFFFu)/65536.f; }  // G_TEXTURE
            else if (op == 0x03u) { uint32_t idx = (w0>>16)&0xFFu; if (idx>=0x86u && !(idx>0x94u)) loadLight(rdram, resolveAddr(w1), (int)(idx-0x86u)/2); }  // G_MOVEMEM G_MV_Ln
            else if (op == 0xBCu && (w0&0xFFu)==2u) g_numDirLights = std::max(0, std::min((int)((w1 - 0x80000000u)/32u) - 1, 7));  // G_MW_NUMLIGHT
        }
        if (op == 0xFAu) { g_primR=((w1>>24)&0xFFu)/255.f; g_primG=((w1>>16)&0xFFu)/255.f; g_primB=((w1>>8)&0xFFu)/255.f; g_primA=(w1&0xFFu)/255.f; }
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
            appendVerts(frame, false, 0, quad, 6);  // sin profundidad ni culling
        }
    }
    if (!frame.verts.empty()) {
        size_t nTris = frame.verts.size() / 3, nBatches = frame.batches.size();
        {
            std::lock_guard<std::mutex> lk(g_triMutex);
            g_submittedTris = std::move(frame.verts); g_submittedBatches = std::move(frame.batches); ++g_submitSeq;
        }
        uint32_t dc = ++g_drawCalls;
        static size_t s_maxTris = 0; bool newMax = nTris > s_maxTris; if (newMax) s_maxTris = nTris;
        if (!(dc > 5) || (dc % 120 == 0) || newMax)
            RCP_LOGI("RCP Frame #%u (%s): dl=0x%08X tris=%zu batches=%zu vtx=%u lit=%u mtx=%u zbTris=%u cullTris=%u texTris=%u rects=%u zclr=%u%s",
                     dc, f2?"F3DEX2":"Fast3D", rawDl, nTris, nBatches, g_stats.vtx, g_stats.litVtx, g_stats.mtx,
                     g_stats.zbTris, g_stats.cullTris, g_stats.texTris, g_stats.rects, g_stats.zClears, newMax ? " [max]" : "");
    }
}

extern "C" void rcp_hle_render_gl(int viewportW, int viewportH) {
    static std::vector<DrawBatch> s_batches;  // copia propia del hilo GL
    static uint32_t s_uploadedSeq = 0;
    static GLsizeiptr s_vboCap = 0;
    if (g_rcpProg && !glIsProgram(g_rcpProg)) {  // contexto EGL recreado: los objetos anteriores ya no existen
        g_rcpProg = g_rcpVao = g_rcpVbo = 0; s_vboCap = 0; s_uploadedSeq = 0; s_batches.clear();
    }
    GLint prevVao = 0; glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &prevVao);
    if (!g_rcpProg) {
        const char* vs = "#version 300 es\nlayout(location=0)in vec4 aP;layout(location=1)in vec4 aC;layout(location=2)in vec2 aUV;out vec4 vC;out vec2 vUV;void main(){vC=aC;vUV=aUV;gl_Position=aP;}\n";
        const char* fs = "#version 300 es\nprecision mediump float;in vec4 vC;in vec2 vUV;out vec4 fC;void main(){fC=vC;}\n";
        auto c = [](GLenum t, const char* s) { GLuint sh = glCreateShader(t); glShaderSource(sh, 1, &s, nullptr); glCompileShader(sh); return sh; };
        GLuint v = c(GL_VERTEX_SHADER, vs), f = c(GL_FRAGMENT_SHADER, fs);
        g_rcpProg = glCreateProgram(); glAttachShader(g_rcpProg, v); glAttachShader(g_rcpProg, f); glLinkProgram(g_rcpProg);
        glDeleteShader(v); glDeleteShader(f);
        glGenVertexArrays(1, &g_rcpVao); glGenBuffers(1, &g_rcpVbo);
        glBindVertexArray(g_rcpVao); glBindBuffer(GL_ARRAY_BUFFER, g_rcpVbo);
        glEnableVertexAttribArray(0); glVertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, sizeof(GlVertex), (void*)0);
        glEnableVertexAttribArray(1); glVertexAttribPointer(1, 4, GL_FLOAT, GL_FALSE, sizeof(GlVertex), (void*)(4 * sizeof(float)));
        glEnableVertexAttribArray(2); glVertexAttribPointer(2, 2, GL_FLOAT, GL_FALSE, sizeof(GlVertex), (void*)(8 * sizeof(float)));
        GLint linked = 0, depthBits = 0; glGetProgramiv(g_rcpProg, GL_LINK_STATUS, &linked); glGetIntegerv(GL_DEPTH_BITS, &depthBits);
        RCP_LOGI("RCP GL init: link=%d depthBits=%d", linked, depthBits);
    }
    glBindVertexArray(g_rcpVao); glBindBuffer(GL_ARRAY_BUFFER, g_rcpVbo);
    {
        std::lock_guard<std::mutex> lk(g_triMutex);
        if (g_submitSeq != s_uploadedSeq) {
            GLsizeiptr bytes = (GLsizeiptr)(g_submittedTris.size() * sizeof(GlVertex));
            if (bytes > s_vboCap) { s_vboCap = bytes * 2; glBufferData(GL_ARRAY_BUFFER, s_vboCap, nullptr, GL_DYNAMIC_DRAW); }
            glBufferSubData(GL_ARRAY_BUFFER, 0, bytes, g_submittedTris.data());
            s_batches = g_submittedBatches; s_uploadedSeq = g_submitSeq;
        }
    }
    if (s_batches.empty()) { glBindVertexArray((GLuint)prevVao); glBindBuffer(GL_ARRAY_BUFFER, 0); return; }
    float asp = (float)viewportW / (float)viewportH, tAsp = 4.f / 3.f;
    int vw = (asp > tAsp) ? (int)(viewportH * tAsp) : viewportW, vh = (asp > tAsp) ? viewportH : (int)(viewportW / tAsp);
    glViewport((viewportW - vw) / 2, (viewportH - vh) / 2, vw, vh);
    glUseProgram(g_rcpProg);
    glDepthMask(GL_TRUE); glClearDepthf(1.f); glClear(GL_DEPTH_BUFFER_BIT);
    glDepthFunc(GL_LEQUAL); glFrontFace(GL_CCW);
    for (const DrawBatch& b : s_batches) {
        if (b.depth) glEnable(GL_DEPTH_TEST); else glDisable(GL_DEPTH_TEST);
        if (b.cull) { glEnable(GL_CULL_FACE); glCullFace(b.cull == 1 ? GL_FRONT : GL_BACK); } else glDisable(GL_CULL_FACE);
        glDrawArrays(GL_TRIANGLES, b.first, b.count);
    }
    // Restaurar estado para el HUD tactil que dibuja main.cpp a continuacion
    glDisable(GL_DEPTH_TEST); glDisable(GL_CULL_FACE);
    glBindVertexArray((GLuint)prevVao); glBindBuffer(GL_ARRAY_BUFFER, 0);
    glViewport(0, 0, viewportW, viewportH);
}
