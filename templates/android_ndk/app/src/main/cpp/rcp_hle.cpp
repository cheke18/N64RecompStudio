#include "rcp_hle.h"
#include <GLES3/gl3.h>
#include <cstring>
#include <cmath>
#include <vector>
#include <mutex>
#include <atomic>
#include <algorithm>

struct GlVertex {
    float x, y, z, w;
    float r, g, b, a;
};

struct RspVertex {
    float x, y, z, w;
    float r, g, b, a;
};

static std::vector<uint8_t> g_dmem(4096, 0);
static std::vector<uint32_t> g_segments(16, 0);
static std::vector<RspVertex> g_vtxBuf(64);
static std::vector<float> g_mvp(16, 0.0f);
static float g_fillR = 0.0f, g_fillG = 0.0f, g_fillB = 0.0f, g_fillA = 1.0f;

static std::mutex g_triMutex;
static std::vector<GlVertex> g_submittedTris;
static std::atomic<uint32_t> g_drawCalls{ 0 };
static GLuint g_rcpProg = 0;

static void setIdentity(std::vector<float>& m) {
    std::fill(m.begin(), m.end(), 0.0f);
    m.at(0) = 1.0f; m.at(5) = 1.0f; m.at(10) = 1.0f; m.at(15) = 1.0f;
}

extern "C" void rcp_hle_init(void) {
    std::fill(g_dmem.begin(), g_dmem.end(), 0);
    std::fill(g_segments.begin(), g_segments.end(), 0);
    setIdentity(g_mvp);
}

extern "C" void rcp_hle_write_dmem(uint32_t offset, uint32_t val) {
    uint32_t off = offset & 0xFFCu;
    g_dmem.at(off + 0) = (uint8_t)(val >> 24);
    g_dmem.at(off + 1) = (uint8_t)(val >> 16);
    g_dmem.at(off + 2) = (uint8_t)(val >> 8);
    g_dmem.at(off + 3) = (uint8_t)(val);
}

extern "C" uint32_t rcp_hle_read_dmem(uint32_t offset) {
    uint32_t off = offset & 0xFFCu;
    return ((uint32_t)g_dmem.at(off + 0) << 24) |
           ((uint32_t)g_dmem.at(off + 1) << 16) |
           ((uint32_t)g_dmem.at(off + 2) << 8)  |
           ((uint32_t)g_dmem.at(off + 3));
}

extern "C" uint32_t rcp_hle_get_draw_calls(void) {
    return g_drawCalls.load();
}

static uint32_t resolveAddr(uint32_t addr) {
    uint32_t seg = (addr >> 24) & 0x0Fu;
    if (addr >= 0x80000000u && addr < 0xC0000000u) return addr & 0x007FFFFFu;
    return (g_segments.at(seg) + (addr & 0x00FFFFFFu)) & 0x007FFFFFu;
}

static uint32_t rdBE32(const uint8_t* p) {
    return ((uint32_t)(*(p + 0)) << 24) | ((uint32_t)(*(p + 1)) << 16) | ((uint32_t)(*(p + 2)) << 8) | (uint32_t)(*(p + 3));
}

static int16_t rdBE16S(const uint8_t* p) {
    return (int16_t)(((uint16_t)(*(p + 0)) << 8) | (uint16_t)(*(p + 1)));
}
static void loadN64Matrix(const uint8_t* src, std::vector<float>& outM) {
    for (int r = 0; r < 4; ++r) {
        for (int c = 0; c < 4; ++c) {
            int idx = r * 4 + c;
            int32_t hi = (int16_t)(((uint16_t)(*(src + idx * 2)) << 8) | *(src + idx * 2 + 1));
            uint32_t lo = ((uint16_t)(*(src + 32 + idx * 2)) << 8) | *(src + 32 + idx * 2 + 1);
            outM.at(c * 4 + r) = (float)hi + ((float)lo / 65536.0f);
        }
    }
}

static void pushTri(std::vector<GlVertex>& tris, int i0, int i1, int i2) {
    if (i0 < 0 || i0 >= 64 || i1 < 0 || i1 >= 64 || i2 < 0 || i2 >= 64) return;
    std::vector<int> ids = { i0, i1, i2 };
    for (int k = 0; k < 3; ++k) {
        const RspVertex& v = g_vtxBuf.at(ids.at(k));
        tris.push_back({ v.x, v.y, v.z, v.w, v.r, v.g, v.b, v.a });
    }
}

extern "C" void rcp_hle_submit_task(const uint8_t* rdram, size_t rdramSize) {
    if (!rdram || rdramSize < 0x00800000u) return;
    uint32_t taskType = rcp_hle_read_dmem(0xFC0u);
    if (taskType != 1u) return;

    uint32_t dlAddr = resolveAddr(rcp_hle_read_dmem(0xFF0u));
    if (dlAddr == 0 || dlAddr + 8 >= 0x00800000u) return;

    std::vector<GlVertex> frameTris;
    frameTris.reserve(1024);

    std::vector<uint32_t> stack(16, 0);
    int sp = 0;
    uint32_t pc = dlAddr;
    int steps = 0;

    while (pc + 8 <= 0x00800000u && steps++ < 16384) {
        uint32_t w0 = rdBE32(rdram + pc);
        uint32_t w1 = rdBE32(rdram + pc + 4);
        pc += 8;
        uint8_t op = (uint8_t)(w0 >> 24);

        if (op == 0xB8u || op == 0xDFu) {
            if (sp > 0) { pc = stack.at(--sp); continue; }
            break;
        }
        if (op == 0x06u || op == 0xDEu) {
            uint32_t target = resolveAddr(w1);
            if (((w0 >> 16) & 0xFFu) == 0 && sp < 16) stack.at(sp++) = pc;
            if (target > 0 && target < 0x00800000u) pc = target;
            else break;
        } else if (op == 0xBCu || op == 0xDBu) {
            if (((w0 >> 16) & 0xFFu) == 0x06u) {
                uint32_t segIdx = (w0 & 0xFFFFu) / 4u;
                if (segIdx < 16u) g_segments.at(segIdx) = w1 & 0x00FFFFFFu;
            }
        } else if (op == 0xDAu) {
            uint32_t mAddr = resolveAddr(w1);
            if (mAddr + 64 <= 0x00800000u) loadN64Matrix(rdram + mAddr, g_mvp);
        } else if (op == 0x01u) {
            uint32_t n = (w0 >> 12) & 0xFFu;
            uint32_t v0 = ((w0 & 0xFFu) / 2u) - n;
            uint32_t vAddr = resolveAddr(w1);
            if (n <= 64 && v0 + n <= 64 && vAddr + n * 16 <= 0x00800000u) {
                for (uint32_t i = 0; i < n; ++i) {
                    const uint8_t* vp = rdram + vAddr + i * 16;
                    float vx = (float)rdBE16S(vp + 0);
                    float vy = (float)rdBE16S(vp + 2);
                    float vz = (float)rdBE16S(vp + 4);
                    float cx = g_mvp.at(0) * vx + g_mvp.at(4) * vy + g_mvp.at(8)  * vz + g_mvp.at(12);
                    float cy = g_mvp.at(1) * vx + g_mvp.at(5) * vy + g_mvp.at(9)  * vz + g_mvp.at(13);
                    float cz = g_mvp.at(2) * vx + g_mvp.at(6) * vy + g_mvp.at(10) * vz + g_mvp.at(14);
                    float cw = g_mvp.at(3) * vx + g_mvp.at(7) * vy + g_mvp.at(11) * vz + g_mvp.at(15);
                    if (std::fabs(cw) < 0.0001f) cw = 1.0f;
                    g_vtxBuf.at(v0 + i) = { cx, cy, cz, cw, *(vp + 12) / 255.f, *(vp + 13) / 255.f, *(vp + 14) / 255.f, *(vp + 15) / 255.f };
                }
            }
        } else if (op == 0x05u) {
            pushTri(frameTris, ((w0 >> 16) & 0xFFu) / 2, ((w0 >> 8) & 0xFFu) / 2, (w0 & 0xFFu) / 2);
        } else if (op == 0x06u) {
            pushTri(frameTris, ((w0 >> 16) & 0xFFu) / 2, ((w0 >> 8) & 0xFFu) / 2, (w0 & 0xFFu) / 2);
            pushTri(frameTris, ((w1 >> 16) & 0xFFu) / 2, ((w1 >> 8) & 0xFFu) / 2, (w1 & 0xFFu) / 2);
        } else if (op == 0xF7u) {
            uint16_t c16 = (uint16_t)(w1 & 0xFFFFu);
            g_fillR = ((c16 >> 11) & 0x1F) / 31.0f;
            g_fillG = ((c16 >> 6) & 0x1F) / 31.0f;
            g_fillB = ((c16 >> 1) & 0x1F) / 31.0f;
            g_fillA = 1.0f;
        } else if (op == 0xF6u) {
            float x1 = ((w0 >> 12) & 0xFFFu) / 4.0f, y1 = (w0 & 0xFFFu) / 4.0f;
            float x0 = ((w1 >> 12) & 0xFFFu) / 4.0f, y0 = (w1 & 0xFFFu) / 4.0f;
            float nx0 = (x0 / 160.0f) - 1.0f, ny0 = 1.0f - (y0 / 120.0f);
            float nx1 = (x1 / 160.0f) - 1.0f, ny1 = 1.0f - (y1 / 120.0f);
            frameTris.push_back({ nx0, ny0, 0, 1, g_fillR, g_fillG, g_fillB, g_fillA });
            frameTris.push_back({ nx1, ny0, 0, 1, g_fillR, g_fillG, g_fillB, g_fillA });
            frameTris.push_back({ nx0, ny1, 0, 1, g_fillR, g_fillG, g_fillB, g_fillA });
            frameTris.push_back({ nx1, ny0, 0, 1, g_fillR, g_fillG, g_fillB, g_fillA });
            frameTris.push_back({ nx1, ny1, 0, 1, g_fillR, g_fillG, g_fillB, g_fillA });
            frameTris.push_back({ nx0, ny1, 0, 1, g_fillR, g_fillG, g_fillB, g_fillA });
        }
    }

    if (!frameTris.empty()) {
        std::lock_guard<std::mutex> lk(g_triMutex);
        g_submittedTris = std::move(frameTris);
        g_drawCalls++;
    }
}

extern "C" void rcp_hle_render_gl(int viewportW, int viewportH) {
    std::vector<GlVertex> tris;
    {
        std::lock_guard<std::mutex> lk(g_triMutex);
        if (g_submittedTris.empty()) return;
        tris = g_submittedTris;
    }
    if (!g_rcpProg) {
        const char* vs = "#version 300 es\nlayout(location=0)in vec4 aP;layout(location=1)in vec4 aC;out vec4 vC;void main(){vC=aC;gl_Position=aP;}\n";
        const char* fs = "#version 300 es\nprecision mediump float;in vec4 vC;out vec4 fC;void main(){fC=vC;}\n";
        auto c = [](GLenum t, const char* s) { GLuint sh = glCreateShader(t); glShaderSource(sh, 1, &s, nullptr); glCompileShader(sh); return sh; };
        GLuint v = c(GL_VERTEX_SHADER, vs), f = c(GL_FRAGMENT_SHADER, fs);
        g_rcpProg = glCreateProgram(); glAttachShader(g_rcpProg, v); glAttachShader(g_rcpProg, f); glLinkProgram(g_rcpProg);
        glDeleteShader(v); glDeleteShader(f);
    }

    float asp = (float)viewportW / (float)viewportH, tAsp = 4.0f / 3.0f;
    int vw = (asp > tAsp) ? (int)(viewportH * tAsp) : viewportW;
    int vh = (asp > tAsp) ? viewportH : (int)(viewportW / tAsp);
    glViewport((viewportW - vw) / 2, (viewportH - vh) / 2, vw, vh);

    glUseProgram(g_rcpProg);
    GLuint vbo = 0; glGenBuffers(1, &vbo); glBindBuffer(GL_ARRAY_BUFFER, vbo);
    glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)(tris.size() * sizeof(GlVertex)), tris.data(), GL_STREAM_DRAW);
    glEnableVertexAttribArray(0); glVertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, sizeof(GlVertex), (void*)0);
    glEnableVertexAttribArray(1); glVertexAttribPointer(1, 4, GL_FLOAT, GL_FALSE, sizeof(GlVertex), (void*)(4 * sizeof(float)));
    glDrawArrays(GL_TRIANGLES, 0, (GLsizei)tris.size());
    glDeleteBuffers(1, &vbo);
}

