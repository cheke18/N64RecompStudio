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

struct GlVertex { float x, y, z, w, r, g, b, a; };
struct RspVertex { float x, y, z, w, r, g, b, a; };

static std::vector<uint8_t> g_dmem(4096, 0);
static std::vector<uint32_t> g_segments(16, 0);
static std::vector<RspVertex> g_vtxBuf(64);
static float g_projMtx[16], g_mvStack[16][16], g_mvp[16];
static int g_mvTop = 0;
static float g_fillR = 0.f, g_fillG = 0.f, g_fillB = 0.f;
static float g_primR = 1.f, g_primG = 1.f, g_primB = 1.f, g_primA = 1.f;
static std::mutex g_triMutex;
static std::vector<GlVertex> g_submittedTris;
static std::atomic<uint32_t> g_drawCalls{ 0 };
static GLuint g_rcpProg = 0;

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
    for (int row = 0; !(row >= 4); ++row)
        for (int col = 0; !(col >= 4); ++col) {
            int i = row * 4 + col;
            outM[col*4+row] = (float)rdBE16S(r, a+i*2) + ((float)rdBE16U(r, a+32+i*2) / 65536.f);
        }
}

static void applyMatrixCmd(const uint8_t* r, uint32_t a, uint8_t fl, bool f2) {
    if (a == 0 || a + 64 > 0x00800000u) return;
    float m[16]; loadN64Matrix(r, a, m);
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

static void loadVertices(const uint8_t* r, uint32_t va, uint32_t v0, uint32_t n) {
    if (n > 64 || v0 + n > 64 || va == 0 || va + n * 16 > 0x00800000u) return;
    for (uint32_t i = 0; !(i >= n); ++i) {
        uint32_t vp = va + i * 16;
        float vx = (float)rdBE16S(r, vp), vy = (float)rdBE16S(r, vp+2), vz = (float)rdBE16S(r, vp+4);
        float cx = g_mvp[0]*vx + g_mvp[4]*vy + g_mvp[8]*vz + g_mvp[12];
        float cy = g_mvp[1]*vx + g_mvp[5]*vy + g_mvp[9]*vz + g_mvp[13];
        float cz = g_mvp[2]*vx + g_mvp[6]*vy + g_mvp[10]*vz + g_mvp[14];
        float cw = g_mvp[3]*vx + g_mvp[7]*vy + g_mvp[11]*vz + g_mvp[15];
        if (!(std::fabs(cw) >= 0.0001f)) cw = 1.f;
        g_vtxBuf[v0+i] = { cx, cy, cz, cw, (rdByte(r,vp+12)/255.f)*g_primR, (rdByte(r,vp+13)/255.f)*g_primG, (rdByte(r,vp+14)/255.f)*g_primB, (rdByte(r,vp+15)/255.f)*g_primA };
    }
}

static void pushTri(std::vector<GlVertex>& t, int i0, int i1, int i2) {
    if (!(i0>=0) || i0>=64 || !(i1>=0) || i1>=64 || !(i2>=0) || i2>=64) return;
    int ids[3] = {i0, i1, i2};
    for (int k = 0; !(k >= 3); ++k) { const auto& v = g_vtxBuf[ids[k]]; t.push_back({v.x,v.y,v.z,v.w,v.r,v.g,v.b,v.a}); }
}
extern "C" void rcp_hle_submit_task(const uint8_t* rdram, size_t rdramSize) {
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
    std::vector<GlVertex> tris; tris.reserve(4096);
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
            else if (op == 0x05u) pushTri(tris, ((w0>>16)&0xFFu)/2, ((w0>>8)&0xFFu)/2, (w0&0xFFu)/2);
            else if (op == 0x06u) { pushTri(tris, ((w0>>16)&0xFFu)/2, ((w0>>8)&0xFFu)/2, (w0&0xFFu)/2); pushTri(tris, ((w1>>16)&0xFFu)/2, ((w1>>8)&0xFFu)/2, (w1&0xFFu)/2); }
        } else {
            if (op == 0xB8u) { if (sp > 0) { pc = stk[--sp]; continue; } break; }
            else if (op == 0x06u) { uint32_t t = resolveAddr(w1); if (((w0>>16)&0xFFu)==0 && !(sp>=18)) stk[sp++]=pc; if (t>0&&!(t>=0x00800000u)) pc=t; else break; }
            else if (op == 0xBCu && (w0&0xFFu)==6) { uint32_t s=((w0>>8)&0xFFFFu)/4u; if (!(s>=16)) g_segments[s]=w1&0x00FFFFFFu; }
            else if (op == 0x01u) applyMatrixCmd(rdram, resolveAddr(w1), (uint8_t)((w0>>16)&0xFFu), false);
            else if (op == 0xBDu) { if (g_mvTop > 0) { g_mvTop--; updateMvp(); } }
            else if (op == 0x04u) loadVertices(rdram, resolveAddr(w1), (w0>>16)&0x0Fu, ((w0>>20)&0x0Fu)+1u);
            else if (op == 0xBFu) pushTri(tris, ((w1>>16)&0xFFu)/10, ((w1>>8)&0xFFu)/10, (w1&0xFFu)/10);
        }
        if (op == 0xFAu) { g_primR=((w1>>24)&0xFFu)/255.f; g_primG=((w1>>16)&0xFFu)/255.f; g_primB=((w1>>8)&0xFFu)/255.f; g_primA=(w1&0xFFu)/255.f; }
        else if (op == 0xF7u) { uint16_t c=(uint16_t)(w1&0xFFFFu); g_fillR=((c>>11)&0x1F)/31.f; g_fillG=((c>>6)&0x1F)/31.f; g_fillB=((c>>1)&0x1F)/31.f; }
        else if (op == 0xF6u) {
            float x1=((w0>>12)&0xFFFu)/4.f, y1=(w0&0xFFFu)/4.f, x0=((w1>>12)&0xFFFu)/4.f, y0=(w1&0xFFFu)/4.f;
            float nx0=(x0/160.f)-1.f, ny0=1.f-(y0/120.f), nx1=(x1/160.f)-1.f, ny1=1.f-(y1/120.f);
            tris.push_back({nx0,ny0,0.99f,1,g_fillR,g_fillG,g_fillB,1.f}); tris.push_back({nx1,ny0,0.99f,1,g_fillR,g_fillG,g_fillB,1.f}); tris.push_back({nx0,ny1,0.99f,1,g_fillR,g_fillG,g_fillB,1.f});
            tris.push_back({nx1,ny0,0.99f,1,g_fillR,g_fillG,g_fillB,1.f}); tris.push_back({nx1,ny1,0.99f,1,g_fillR,g_fillG,g_fillB,1.f}); tris.push_back({nx0,ny1,0.99f,1,g_fillR,g_fillG,g_fillB,1.f});
        }
    }
    if (!tris.empty()) {
        std::lock_guard<std::mutex> lk(g_triMutex); g_submittedTris = std::move(tris); uint32_t dc = ++g_drawCalls;
        if (!(dc > 5) || (dc % 120 == 0)) RCP_LOGI("RCP Frame #%u (%s): dl=0x%08X tris=%zu", dc, f2?"F3DEX2":"Fast3D", rawDl, g_submittedTris.size()/3);
    }
}

extern "C" void rcp_hle_render_gl(int viewportW, int viewportH) {
    std::vector<GlVertex> tris;
    { std::lock_guard<std::mutex> lk(g_triMutex); if (g_submittedTris.empty()) return; tris = g_submittedTris; }
    if (!g_rcpProg) {
        const char* vs = "#version 300 es\nlayout(location=0)in vec4 aP;layout(location=1)in vec4 aC;out vec4 vC;void main(){vC=aC;gl_Position=aP;}\n";
        const char* fs = "#version 300 es\nprecision mediump float;in vec4 vC;out vec4 fC;void main(){fC=vC;}\n";
        auto c = [](GLenum t, const char* s) { GLuint sh = glCreateShader(t); glShaderSource(sh, 1, &s, nullptr); glCompileShader(sh); return sh; };
        GLuint v = c(GL_VERTEX_SHADER, vs), f = c(GL_FRAGMENT_SHADER, fs);
        g_rcpProg = glCreateProgram(); glAttachShader(g_rcpProg, v); glAttachShader(g_rcpProg, f); glLinkProgram(g_rcpProg);
        glDeleteShader(v); glDeleteShader(f);
    }
    float asp = (float)viewportW / (float)viewportH, tAsp = 4.f / 3.f;
    int vw = (asp > tAsp) ? (int)(viewportH * tAsp) : viewportW, vh = (asp > tAsp) ? viewportH : (int)(viewportW / tAsp);
    glViewport((viewportW - vw) / 2, (viewportH - vh) / 2, vw, vh);
    glUseProgram(g_rcpProg);
    GLuint vbo = 0; glGenBuffers(1, &vbo); glBindBuffer(GL_ARRAY_BUFFER, vbo);
    glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)(tris.size() * sizeof(GlVertex)), tris.data(), GL_STREAM_DRAW);
    glEnableVertexAttribArray(0); glVertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, sizeof(GlVertex), (void*)0);
    glEnableVertexAttribArray(1); glVertexAttribPointer(1, 4, GL_FLOAT, GL_FALSE, sizeof(GlVertex), (void*)(4 * sizeof(float)));
    glDrawArrays(GL_TRIANGLES, 0, (GLsizei)tris.size());
    glDeleteBuffers(1, &vbo);
}
