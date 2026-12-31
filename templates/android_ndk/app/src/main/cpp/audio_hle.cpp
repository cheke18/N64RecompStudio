#include "audio_hle.h"
#include "rcp_hle.h"
#include "rsp_lle.h"
#include <aaudio/AAudio.h>
#include <android/log.h>
#include <algorithm>
#include <cmath>
#include <atomic>
#include <cstring>
#include <ctime>
#include <mutex>
#include <utility>
#include <vector>

#define AUD_LOGI(...) __android_log_print(ANDROID_LOG_INFO, "N64RecompPort", __VA_ARGS__)

namespace {

// ---- Estado del "RSP de audio" ---------------------------------------------------------------
constexpr uint32_t kRdramMask = 0x007FFFFFu;
constexpr uint32_t kDmemMask = 0xFFFFu;

// Banderas de los comandos
constexpr uint32_t A_INIT = 0x01, A_LOOP = 0x02, A_LEFT = 0x02, A_VOL = 0x04, A_AUX = 0x08;

struct AudioState {
    uint32_t segment[16] = {};
    uint16_t in = 0, out = 0, count = 0;                 // A_SETBUFF
    uint16_t dryRight = 0, wetLeft = 0, wetRight = 0;    // A_SETBUFF con A_AUX
    int16_t volume[2] = {}, target[2] = {}, dry = 0, wet = 0;  // A_SETVOL
    int32_t rate[2] = {};
    uint32_t loop = 0;                                   // A_SETLOOP
    int16_t book[16 * 8 * 2] = {};                       // A_LOADADPCM
    uint16_t envValue[3] = {}, envStep[3] = {};          // NEAD: volumen izquierdo, derecho y de reverberacion
    int32_t rampRate[2] = {};                            // n_audio: incremento de volumen cada 8 muestras (Q16.16)
};
AudioState g_au;
uint8_t g_dmem[0x10000];  // memoria de trabajo, en orden big-endian
std::mutex g_taskMutex;

std::atomic<uint32_t> g_tasks{ 0 }, g_commands{ 0 }, g_unknown{ 0 };

inline int16_t clamp16(int64_t v) { return (int16_t)std::max<int64_t>(-32768, std::min<int64_t>(32767, v)); }

// Margen de mezcla: las voces entran en los canales al 80 %. Algunas mezclas llegaban a fondo de escala al sumarse
// y la saturacion de la RSP aplanaba las crestas; la salida recupera casi todo el volumen con un limitador suave
int32_t g_voiceGain = 205;  // 256 solo al comparar con el microcodigo
bool g_linearRamps = false;  // la version de la ABI1 con rampas lineales (ver linearRamps)
inline int32_t voiceSample(int32_t sample) { return (sample * g_voiceGain) >> 8; }

// Limitador de salida: ganancia 1,1 y rodilla suave desde el 80 % del fondo de escala, que nunca llega a alcanzar
inline int16_t softLimit(int32_t sample) {
    constexpr float kKnee = 26214.f, kRoom = 32767.f - kKnee;
    const float level = std::fabs((float)sample) * 1.1f;
    const float out = level <= kKnee ? level : kKnee + kRoom * std::tanh((level - kKnee) / kRoom);
    return (int16_t)(sample < 0 ? -out : out);
}

inline int16_t dmemRead(uint32_t at) { return (int16_t)((g_dmem[at & kDmemMask] << 8) | g_dmem[(at + 1) & kDmemMask]); }
inline void dmemWrite(uint32_t at, int16_t v) { g_dmem[at & kDmemMask] = (uint8_t)((uint16_t)v >> 8); g_dmem[(at + 1) & kDmemMask] = (uint8_t)v; }

inline uint8_t ramRead8(const uint8_t* r, uint32_t a) { return r[(a & kRdramMask) ^ 3u]; }
inline void ramWrite8(uint8_t* r, uint32_t a, uint8_t v) { r[(a & kRdramMask) ^ 3u] = v; }
inline int16_t ramRead16(const uint8_t* r, uint32_t a) { return (int16_t)((ramRead8(r, a) << 8) | ramRead8(r, a + 1)); }
inline void ramWrite16(uint8_t* r, uint32_t a, int16_t v) { ramWrite8(r, a, (uint8_t)((uint16_t)v >> 8)); ramWrite8(r, a + 1, (uint8_t)v); }
inline int32_t ramRead32(const uint8_t* r, uint32_t a) { return (int32_t)(((uint32_t)(uint16_t)ramRead16(r, a) << 16) | (uint16_t)ramRead16(r, a + 2)); }
inline void ramWrite32(uint8_t* r, uint32_t a, int32_t v) { ramWrite16(r, a, (int16_t)(v >> 16)); ramWrite16(r, a + 2, (int16_t)v); }

uint32_t resolve(uint32_t address) { return (g_au.segment[(address >> 24) & 0x0Fu] + (address & 0x00FFFFFFu)) & kRdramMask; }

inline uint32_t alignUp(uint32_t v, uint32_t to) { return (v + to - 1) & ~(to - 1); }

// ---- Comandos ----------------------------------------------------------------------------------
void clearBuffer(uint32_t dmem, uint32_t count) {
    for (uint32_t i = 0; i < alignUp(count, 16); ++i) g_dmem[(dmem + i) & kDmemMask] = 0;
}

// La linea de retardo de la reverberacion solo la escribe y la lee el audio. Un juego puede liberarla con una tarea de
// audio aun pendiente (Indy Racing 2000 al cambiar de escena): al escribirla despues pisaba la cabecera de un bloque libre
// y la siguiente carga no encontraba memoria. Si ya no contiene lo que el audio dejo alli, es de otro y no se escribe
uint8_t g_saved[0x00800000];       // lo ultimo que escribio el audio
uint8_t g_blocks[0x00800000 / 8];  // por cada 8 bytes: 1 escrito, 2 leido

// Lee un bloque de la RDRAM a la memoria de trabajo (A_LOADBUFF). Direcciones y tamanos van de 8 en 8 bytes
void loadBlock(const uint8_t* r, uint32_t address, uint32_t dmem, uint32_t count) {
    for (uint32_t i = 0; i < count; ++i) {
        g_dmem[(dmem + i) & kDmemMask] = ramRead8(r, address + i);
        g_blocks[((address + i) & kRdramMask) >> 3] |= 2;
    }
}

// Escribe un bloque de la memoria de trabajo en la RDRAM (A_SAVEBUFF)
void saveBlock(uint8_t* r, uint32_t address, uint32_t dmem, uint32_t count) {
    bool delayLine = !(address & 7u), changed = false, used = false;
    for (uint32_t i = 0; i < count && delayLine; ++i) {
        const uint32_t at = (address + i) & kRdramMask;
        delayLine = g_blocks[at >> 3] == 3;
        const uint8_t now = ramRead8(r, at);
        changed |= now != g_saved[at];
        used |= now != 0;  // todo a cero: el juego la ha vaciado, sigue siendo del audio
    }
    const bool reused = delayLine && changed && used;
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t at = (address + i) & kRdramMask;
        if (reused) { g_blocks[at >> 3] = 0; continue; }
        const uint8_t value = g_dmem[(dmem + i) & kDmemMask];
        ramWrite8(r, at, value);
        g_saved[at] = value;
        g_blocks[at >> 3] |= 1;
    }
}

void loadBuffer(const uint8_t* r, uint32_t address) { loadBlock(r, address, g_au.in, alignUp(g_au.count, 8)); }
void saveBuffer(uint8_t* r, uint32_t address) { saveBlock(r, address, g_au.out, alignUp(g_au.count, 8)); }

void dmemMove(uint32_t from, uint32_t to, uint32_t count) {
    for (uint32_t i = 0; i < alignUp(count, 4); ++i) g_dmem[(to + i) & kDmemMask] = g_dmem[(from + i) & kDmemMask];
}

// VADPCM: cada trama de 9 bytes (cabecera escala/predictor + 16 residuos de 4 bits) produce 16 muestras
void adpcm(uint8_t* r, uint32_t flags, uint32_t stateAddr, bool twoBit = false) {
    int16_t history[16] = {};
    if (!(flags & A_INIT)) {
        const uint32_t from = (flags & A_LOOP) ? g_au.loop : stateAddr;
        for (int i = 0; i < 16; ++i) history[i] = ramRead16(r, from + i * 2u);
    }
    uint32_t in = g_au.in, out = g_au.out;
    for (int i = 0; i < 16; ++i, out += 2) dmemWrite(out, history[i]);  // primero la trama anterior
    int32_t previous2 = history[14], previous1 = history[15];
    for (uint32_t done = 0; done < alignUp(g_au.count, 32); done += 32) {
        const uint8_t header = g_dmem[in++ & kDmemMask];
        const int shift = std::min(header >> 4, twoBit ? 14 : 12);
        const int16_t* book1 = g_au.book + (header & 0x0F) * 16;
        const int16_t* book2 = book1 + 8;
        int32_t residual[16];
        if (twoBit) {
            for (int i = 0; i < 16; i += 4) {
                const uint8_t byte = g_dmem[in++ & kDmemMask];
                for (int k = 0; k < 4; ++k) residual[i + k] = ((((byte >> (6 - 2 * k)) & 3) ^ 2) - 2) * (1 << shift);
            }
        } else {
            for (int i = 0; i < 16; i += 2) {
                const uint8_t byte = g_dmem[in++ & kDmemMask];
                residual[i] = (((byte >> 4) ^ 8) - 8) * (1 << shift);
                residual[i + 1] = (((byte & 15) ^ 8) - 8) * (1 << shift);
            }
        }
        for (int half = 0; half < 2; ++half) {
            const int32_t* res = residual + half * 8;
            int16_t decoded[8];
            for (int i = 0; i < 8; ++i) {
                int64_t acc = (int64_t)book1[i] * previous2 + (int64_t)book2[i] * previous1 + (int64_t)res[i] * 2048;
                for (int k = 0; k < i; ++k) acc += (int64_t)book2[i - 1 - k] * res[k];
                decoded[i] = clamp16(acc >> 11);
            }
            previous2 = decoded[6]; previous1 = decoded[7];
            for (int i = 0; i < 8; ++i, out += 2) { dmemWrite(out, decoded[i]); history[half * 8 + i] = decoded[i]; }
        }
    }
    for (int i = 0; i < 16; ++i) ramWrite16(r, stateAddr + i * 2u, history[i]);
}

// Filtro de 4 puntos y 64 fases del remuestreo. Cada microcodigo lo lleva en sus datos: se localiza por su forma (filas
// que suman la unidad y la fila i es la 63-i al reves), no por una posicion fija. Sin tabla se interpola con una cubica,
// que se separaba del microcodigo original hasta 3100 sobre 32767
int16_t g_filter[64][4];
bool g_hasFilter = false;

void findResampleFilter(const uint8_t* r, uint32_t data) {
    static uint32_t s_data = ~0u;
    if (data == s_data) return;
    s_data = data; g_hasFilter = false;
    for (uint32_t at = 0; at + sizeof(g_filter) <= 0x1000u && !g_hasFilter; at += 2) {
        bool ok = true;
        for (int i = 0; i < 64 && ok; ++i) {
            int32_t sum = 0;
            for (int k = 0; k < 4; ++k) {
                const int16_t c = ramRead16(r, data + at + (i * 4 + k) * 2u);
                sum += c; ok = ok && c == ramRead16(r, data + at + ((63 - i) * 4 + 3 - k) * 2u);
                g_filter[i][k] = c;
            }
            ok = ok && sum > 0x7F00 && sum < 0x8100;
        }
        g_hasFilter = ok;
    }
    if (!g_hasFilter) AUD_LOGI("Audio HLE: el microcodigo no trae tabla de remuestreo, se interpola");
}

// Cambio de velocidad (tono): filtro de 4 puntos segun la fraccion de muestra; `pitch` en Q1.15
void resample(uint8_t* r, uint32_t flags, uint32_t pitch, uint32_t stateAddr) {
    uint32_t in = g_au.in - 8u;  // cuatro muestras de historia antes de la entrada
    uint32_t out = g_au.out;
    uint32_t position = 0;
    if (flags & A_INIT) {
        for (int i = 0; i < 4; ++i) dmemWrite(in + i * 2u, 0);
    } else {
        for (int i = 0; i < 4; ++i) dmemWrite(in + i * 2u, ramRead16(r, stateAddr + i * 2u));
        position = (uint16_t)ramRead16(r, stateAddr + 8u);
    }
    for (uint32_t n = 0; n < alignUp(g_au.count, 16) / 2; ++n, out += 2) {
        if (g_hasFilter) {
            // Como la RSP: cada producto se redondea y las parejas se suman saturando
            const int16_t* c = g_filter[position >> 10];
            int32_t p[4];
            for (int k = 0; k < 4; ++k) p[k] = clamp16(((int32_t)dmemRead(in + k * 2) * c[k] + 0x4000) >> 15);
            dmemWrite(out, clamp16((int32_t)clamp16(p[0] + p[1]) + clamp16(p[2] + p[3])));
        } else {
            const float p0 = dmemRead(in), p1 = dmemRead(in + 2), p2 = dmemRead(in + 4), p3 = dmemRead(in + 6);
            const float t = position / 65536.f;
            const float v = p1 + 0.5f * t * ((p2 - p0) + t * ((2.f * p0 - 5.f * p1 + 4.f * p2 - p3) + t * (3.f * (p1 - p2) + p3 - p0)));
            dmemWrite(out, clamp16((int64_t)v));
        }
        position += pitch << 1;
        in += (position >> 16) * 2u;
        position &= 0xFFFFu;
    }
    for (int i = 0; i < 4; ++i) ramWrite16(r, stateAddr + i * 2u, dmemRead(in + i * 2u));
    ramWrite16(r, stateAddr + 8u, (int16_t)position);
}

// Mezcla con volumen: rampas exponenciales (factor Q16.16 cada 8 muestras) hacia los canales seco y humedo
void envMixer(uint8_t* r, uint32_t flags, uint32_t stateAddr) {
    int32_t value[2], rate[2];  // value en Q16.16
    int32_t target[2];
    int32_t dry, wet;
    if (flags & A_INIT) {
        for (int c = 0; c < 2; ++c) { value[c] = g_au.volume[c] * 65536; target[c] = g_au.target[c] * 65536; rate[c] = g_au.rate[c]; }
        dry = g_au.dry; wet = g_au.wet;
    } else {
        for (int c = 0; c < 2; ++c) {
            value[c] = ramRead32(r, stateAddr + c * 4u);
            target[c] = ramRead32(r, stateAddr + 8u + c * 4u);
            rate[c] = ramRead32(r, stateAddr + 16u + c * 4u);
        }
        dry = ramRead32(r, stateAddr + 24u); wet = ramRead32(r, stateAddr + 28u);
    }
    const bool aux = (flags & A_AUX) != 0;
    const uint32_t samples = alignUp(g_au.count, 16) / 2;
    for (uint32_t base = 0; base < samples; base += 8) {
        int32_t step[2];
        int32_t next[2];
        for (int c = 0; c < 2; ++c) {
            int64_t n = ((int64_t)value[c] * rate[c]) >> 16;
            if (rate[c] >= 0x10000 ? n > target[c] : n < target[c]) n = target[c];
            next[c] = (int32_t)std::max<int64_t>(-0x7FFF0000ll, std::min<int64_t>(0x7FFF0000ll, n));
            step[c] = (int32_t)(((int64_t)next[c] - value[c]) / 8);
        }
        for (uint32_t i = base; i < base + 8; ++i) {
            const int32_t sample = voiceSample(dmemRead(g_au.in + i * 2u));
            const uint32_t dryOut[2] = { g_au.out, g_au.dryRight }, wetOut[2] = { g_au.wetLeft, g_au.wetRight };
            for (int c = 0; c < 2; ++c) {
                value[c] += step[c];
                const int32_t volume = value[c] >> 16;
                const int32_t dryGain = (int32_t)(((int64_t)volume * dry + 0x4000) >> 15);
                const uint32_t at = dryOut[c] + i * 2u;
                dmemWrite(at, clamp16(dmemRead(at) + (((int64_t)sample * dryGain) >> 15)));
                if (aux) {
                    const int32_t wetGain = (int32_t)(((int64_t)volume * wet + 0x4000) >> 15);
                    const uint32_t wetAt = wetOut[c] + i * 2u;
                    dmemWrite(wetAt, clamp16(dmemRead(wetAt) + (((int64_t)sample * wetGain) >> 15)));
                }
            }
        }
        value[0] = next[0]; value[1] = next[1];
    }
    for (int c = 0; c < 2; ++c) {
        ramWrite32(r, stateAddr + c * 4u, value[c]);
        ramWrite32(r, stateAddr + 8u + c * 4u, target[c]);
        ramWrite32(r, stateAddr + 16u + c * 4u, rate[c]);
    }
    ramWrite32(r, stateAddr + 24u, dry); ramWrite32(r, stateAddr + 28u, wet);
}

// La otra ABI1 (GoldenEye): las rampas suman `rate` (Q16.16, con signo) cada 8 muestras, repartido entre ellas, y paran en
// el objetivo. Tratadas como factores, una bajada saltaba al final en 8 muestras y una subida se disparaba: chasquidos en
// cada cambio de volumen. El estado se guarda como lo hace el microcodigo: por canal las partes altas y bajas de las ocho
// muestras del ultimo bloque, objetivo y rampa, y las ganancias seca y de reverberacion
inline int32_t rampAdd(int32_t value, int32_t step) {  // como la RSP: la parte baja da la vuelta y solo satura la alta
    const uint32_t low = (uint32_t)(value & 0xFFFF) + (uint32_t)(step & 0xFFFF);
    const int32_t high = clamp16((int64_t)(value >> 16) + (step >> 16) + (low >> 16));
    return (int32_t)(((uint32_t)high << 16) | (low & 0xFFFFu));
}

void envMixerRamp(uint8_t* r, uint32_t flags, uint32_t stateAddr) {
    int32_t lane[2][8], target[2], rate[2];
    int32_t dry, wet;
    const bool init = (flags & A_INIT) != 0;
    if (init) {
        for (int c = 0; c < 2; ++c) {
            target[c] = g_au.target[c]; rate[c] = g_au.rate[c];
            for (int i = 0; i < 8; ++i) {
                const int64_t part = ((int64_t)rate[c] * (i < 7 ? (i + 1) * 0x2000 : 0xFFFF)) >> 16;
                lane[c][i] = rampAdd((int32_t)((uint32_t)g_au.volume[c] << 16), (int32_t)part);
            }
        }
        dry = g_au.dry; wet = g_au.wet;
    } else {
        for (int c = 0; c < 2; ++c) {
            for (int i = 0; i < 8; ++i)
                lane[c][i] = (int32_t)(((uint32_t)(uint16_t)ramRead16(r, stateAddr + c * 32u + i * 2u) << 16) | (uint16_t)ramRead16(r, stateAddr + c * 32u + 16u + i * 2u));
            target[c] = ramRead16(r, stateAddr + 64u + c * 6u);
            rate[c] = ramRead32(r, stateAddr + 66u + c * 6u);
        }
        dry = ramRead16(r, stateAddr + 76u); wet = ramRead16(r, stateAddr + 78u);
    }
    const bool aux = (flags & A_AUX) != 0;
    const uint32_t samples = alignUp(g_au.count, 16) / 2;
    auto mix = [](uint32_t at, int32_t sample, int32_t gain) {
        dmemWrite(at, clamp16(((int64_t)dmemRead(at) * 0x7FFF + (int64_t)sample * gain + 0x4000) >> 15));
    };
    for (uint32_t base = 0; base < samples; base += 8) {
        for (int c = 0; c < 2; ++c) {
            for (int i = 0; i < 8; ++i) {
                if (base || !init) lane[c][i] = rampAdd(lane[c][i], rate[c]);
                const int32_t level = lane[c][i] >> 16;
                // El sentido lo decide solo la parte entera de la rampa: con 0 < rampa < 1 el microcodigo recorta por abajo
                if ((rate[c] >> 16) > 0 ? level > target[c] : level < target[c]) lane[c][i] = (int32_t)((uint32_t)target[c] << 16) | (lane[c][i] & 0xFFFF);
            }
        }
        for (uint32_t i = 0; i < 8; ++i) {
            const uint32_t n = base + i;
            const int32_t sample = voiceSample(dmemRead(g_au.in + n * 2u));
            const uint32_t dryOut[2] = { g_au.out, g_au.dryRight }, wetOut[2] = { g_au.wetLeft, g_au.wetRight };
            for (int c = 0; c < 2; ++c) {
                const int32_t volume = lane[c][i] >> 16;
                mix(dryOut[c] + n * 2u, sample, clamp16(((int64_t)volume * dry + 0x4000) >> 15));
                if (aux) mix(wetOut[c] + n * 2u, sample, clamp16(((int64_t)volume * wet + 0x4000) >> 15));
            }
        }
    }
    for (int c = 0; c < 2; ++c) {
        for (int i = 0; i < 8; ++i) {
            ramWrite16(r, stateAddr + c * 32u + i * 2u, (int16_t)(lane[c][i] >> 16));
            ramWrite16(r, stateAddr + c * 32u + 16u + i * 2u, (int16_t)lane[c][i]);
        }
        ramWrite16(r, stateAddr + 64u + c * 6u, (int16_t)target[c]);
        ramWrite32(r, stateAddr + 66u + c * 6u, rate[c]);
    }
    ramWrite16(r, stateAddr + 76u, (int16_t)dry); ramWrite16(r, stateAddr + 78u, (int16_t)wet);
}

void mixer(int32_t gain, uint32_t from, uint32_t to) {
    for (uint32_t i = 0; i < alignUp(g_au.count, 32); i += 2)
        dmemWrite(to + i, g_linearRamps ? clamp16(((int64_t)dmemRead(to + i) * 0x7FFF + (int64_t)dmemRead(from + i) * gain + 0x4000) >> 15)
                                        : clamp16(dmemRead(to + i) + ((dmemRead(from + i) * gain) >> 15)));
}

// Intercala dos canales mono en la salida estereo; `count` son los bytes de cada canal
void interleave(uint32_t left, uint32_t right) {
    for (uint32_t i = 0; i < alignUp(g_au.count, 4) / 2; ++i) {
        const int16_t l = dmemRead(left + i * 2u), rr = dmemRead(right + i * 2u);
        dmemWrite(g_au.out + i * 4u, l);
        dmemWrite(g_au.out + i * 4u + 2u, rr);
    }
}

// Filtro de polos (reverberacion de algunos juegos) con el libro cargado
void poleFilter(uint8_t* r, uint32_t flags, int32_t gain, uint32_t stateAddr) {
    const int16_t* book1 = g_au.book;
    const int16_t* book2 = g_au.book + 8;
    int32_t previous2 = 0, previous1 = 0;
    if (!(flags & A_INIT)) { previous2 = ramRead16(r, stateAddr + 4u); previous1 = ramRead16(r, stateAddr + 6u); }
    for (uint32_t done = 0; done < alignUp(g_au.count, 16); done += 16) {
        int32_t frame[8], scaled[8];
        for (int i = 0; i < 8; ++i) { frame[i] = dmemRead(g_au.in + done + i * 2u); scaled[i] = (frame[i] * gain) >> 14; }
        int16_t result[8];
        for (int i = 0; i < 8; ++i) {
            int64_t acc = (int64_t)frame[i] * gain + (int64_t)book1[i] * previous2 + (int64_t)book2[i] * previous1;
            for (int k = 0; k < i; ++k) acc += (int64_t)book2[i - 1 - k] * scaled[k];
            result[i] = clamp16(acc >> 14);
        }
        previous2 = result[6]; previous1 = result[7];
        for (int i = 0; i < 8; ++i) dmemWrite(g_au.out + done + i * 2u, result[i]);
    }
    ramWrite16(r, stateAddr + 4u, (int16_t)previous2); ramWrite16(r, stateAddr + 6u, (int16_t)previous1);
}

// ---- Preguntas al microcodigo del propio juego -------------------------------------------------
// Algunas ordenes cambian de una version a otra del microcodigo sin cambiar de codigo. En vez de reconocer versiones se
// ejecuta una lista corta con el suyo, emulado sobre una copia de la memoria, y se mira lo que saca

// Zona de la copia para la lista y los buferes (64 KiB), lejos del microcodigo
uint32_t probeBase() {
    const uint32_t text = rcp_hle_read_dmem(0xFD0u) & kRdramMask, data = rcp_hle_read_dmem(0xFD8u) & kRdramMask;
    uint32_t base = 0x700000u;
    auto clash = [&](uint32_t a) { return a + 0x10000u > base && a < base + 0x10000u; };
    while (clash(text) || clash(data)) base -= 0x100000u;
    return base;
}

void probeRun(std::vector<uint8_t>& ram, uint32_t base, const std::vector<uint32_t>& commands) {
    for (uint32_t i = 0; i < commands.size(); ++i) ramWrite32(ram.data(), base + i * 4u, (int32_t)commands[i]);
    uint8_t dmem[0x1000];
    for (uint32_t at = 0; at < 0x1000u; at += 4) {
        const uint32_t w = at == 0xFF0u ? base : at == 0xFF4u ? (uint32_t)commands.size() * 4u : rcp_hle_read_dmem(at);
        dmem[at] = (uint8_t)(w >> 24); dmem[at + 1] = (uint8_t)(w >> 16); dmem[at + 2] = (uint8_t)(w >> 8); dmem[at + 3] = (uint8_t)w;
    }
    rsp_lle_run_task(ram.data(), dmem);
}

// A_FILTER: en Zelda: Majora's Mask se filtra con la media de la tabla anterior (guardada en el estado) y la nueva; en
// 1080 Snowboarding, solo con la nueva. Tratando 1080 como Majora, la primera llamada de cada voz salia a la mitad
bool filterAverages(const uint8_t* rdram) {
    static uint32_t s_data = ~0u;
    static bool s_averages = true;
    const uint32_t data = rcp_hle_read_dmem(0xFD8u) & kRdramMask;
    if (data == s_data) return s_averages;
    s_data = data;
    static const int16_t table[8] = { 4000, -3000, 2500, 6000, -1500, 1000, 700, -500 };
    const uint32_t base = probeBase();
    std::vector<uint8_t> ram(rdram, rdram + 0x800000u);
    int16_t x[40];  // las 8 anteriores (estado) y las 32 de la prueba
    for (int i = 0; i < 40; ++i) x[i] = (int16_t)((i * 2971 % 16001) - 8000);
    for (uint32_t i = 0; i < 32u; ++i) ramWrite16(ram.data(), base + 0x1000u + i * 2u, x[8 + i]);
    for (uint32_t i = 0; i < 8u; ++i) {
        ramWrite16(ram.data(), base + 0x1100u + i * 2u, table[i]);
        ramWrite16(ram.data(), base + 0x2000u + i * 2u, x[i]);
        ramWrite16(ram.data(), base + 0x2010u + i * 2u, (int16_t)-table[7 - i]);  // tabla anterior, distinta
    }
    probeRun(ram, base, { 0x14040600u, base + 0x1000u, 0x07020040u, base + 0x1100u, 0x07000600u, base + 0x2000u,
                          0x15040600u, base + 0x3000u });
    bool plain = true;
    for (int n = 0; n < 32 && plain; ++n) {
        int64_t acc = 0x4000;
        for (int k = 0; k < 8; ++k) acc += (int64_t)table[k] * x[8 + n - k];
        plain = ramRead16(ram.data(), base + 0x3000u + n * 2u) == clamp16(acc >> 15);
    }
    s_averages = !plain;
    AUD_LOGI("Audio HLE: el filtro usa %s", s_averages ? "la media de las dos tablas" : "la tabla nueva");
    return s_averages;
}

// ---- Comandos propios de la familia NEAD -----------------------------------------------------
// Cada version del microcodigo se reconoce por una palabra de sus datos (la misma que usan otros emuladores del RSP)
uint32_t g_neadSig = 0;
constexpr uint32_t kNeadMarioKart = 0x11181350u;
constexpr uint32_t kNeadMoveDeDos = 0x1F801250u;  // el ultimo de la familia (Majora's Mask): DMEMMOVE de 2 en 2 bytes

// Mezclador de envolvente: rampas lineales de volumen cada 8 muestras; `invert` cambia la fase de un canal
void envMixerNead(uint32_t w0, uint32_t w1) {
    const uint32_t in = (w0 >> 12) & 0xFF0u;
    // Muestras: de 16 en 16, menos en el de Mario Kart 64 (de 8 en 8), que ademas no tiene intercambio ni fase del eco
    const bool early = g_neadSig == kNeadMarioKart;
    const uint32_t count = alignUp((w0 >> 8) & 0xFFu, early ? 8 : 16);
    const bool swapWet = !early && ((w0 >> 4) & 1u);
    const int32_t invert[4] = { -(int32_t)((w0 >> 1) & 1u), -(int32_t)(w0 & 1u), early ? 0 : -(int32_t)((w0 >> 3) & 1u), early ? 0 : -(int32_t)((w0 >> 2) & 1u) };
    const uint32_t dryLeft = (w1 >> 20) & 0xFF0u, dryRight = (w1 >> 12) & 0xFF0u;
    uint32_t wetLeft = (w1 >> 4) & 0xFF0u, wetRight = (w1 << 4) & 0xFF0u;
    if (swapWet) std::swap(wetLeft, wetRight);
    auto add = [](uint32_t at, int32_t v) { dmemWrite(at, clamp16(dmemRead(at) + v)); };
    for (uint32_t base = 0; base < count; base += 8) {
        for (uint32_t i = base; i < base + 8; ++i) {
            const int32_t sample = voiceSample(dmemRead(in + i * 2u));
            const int16_t left = (int16_t)((int16_t)(((int64_t)sample * g_au.envValue[0]) >> 16) ^ invert[0]);
            const int16_t right = (int16_t)((int16_t)(((int64_t)sample * g_au.envValue[1]) >> 16) ^ invert[1]);
            const int16_t left2 = (int16_t)((int16_t)(((int64_t)left * g_au.envValue[2]) >> 16) ^ invert[2]);
            const int16_t right2 = (int16_t)((int16_t)(((int64_t)right * g_au.envValue[2]) >> 16) ^ invert[3]);
            add(dryLeft + i * 2u, left); add(dryRight + i * 2u, right);
            add(wetLeft + i * 2u, left2); add(wetRight + i * 2u, right2);
        }
        for (int c = 0; c < 3; ++c) g_au.envValue[c] = (uint16_t)std::clamp<int32_t>((int32_t)g_au.envValue[c] + (int16_t)g_au.envStep[c], 0, 0xFFFF);
    }
}

// Cambio de velocidad por repeticion (sin interpolar)
void resampleHold(uint32_t pitch, uint32_t fraction) {
    uint32_t in = g_au.in, position = fraction;
    for (uint32_t n = 0; n < alignUp(g_au.count, 8) / 2; ++n) {
        dmemWrite(g_au.out + n * 2u, dmemRead(in));
        position += pitch << 1;
        in += (position >> 16) * 2u;
        position &= 0xFFFFu;
    }
}

// Los microcodigos NEAD usan codigos >= 0x10 en todas sus tareas (p. ej. cargar y guardar bufer); la ABI1 no
bool isNeadList(const uint8_t* r, uint32_t list, uint32_t size) {
    for (uint32_t off = 0; off + 8 <= size; off += 8)
        if ((ramRead8(r, list + off) & 0xE0u) == 0 && (ramRead8(r, list + off) & 0x10u)) return true;
    return false;
}

// Devuelve false ante un comando que esta familia no define
bool runNeadCommand(uint8_t* r, uint32_t w0, uint32_t w1) {
    const uint32_t flags = (w0 >> 16) & 0xFFu, address = w1 & kRdramMask;
    switch (w0 >> 24) {
        case 0x00: break;                                                                // sin efecto
        // A_FILTER, el filtro de la reverberacion: FIR de 8 coeficientes. El estado son las 8 ultimas muestras de entrada
        // y la tabla anterior, y se filtra con la media de esa tabla y la nueva. Zelda: Majora's Mask lo aplica dentro del
        // bucle de reverberacion de las cuevas: con la ganancia doblada el bucle se desbocaba y sonaba como una alarma
        case 0x07: {
            static uint32_t s_count = 0, s_table = 0;
            if (flags > 1u) { s_count = w0 & 0xFFFFu; s_table = address; break; }
            if (!s_count) break;  // en las versiones sin filtro este codigo es otra orden (G_SEGMENT en Mario Kart 64)
            const uint32_t dmem = w0 & 0xFFFFu;
            const bool averages = filterAverages(r);
            int32_t tap[8], x[16];
            for (int i = 0; i < 8; ++i) {
                x[i] = (flags & A_INIT) ? 0 : ramRead16(r, address + i * 2u);
                tap[i] = ramRead16(r, s_table + i * 2u);
                if (!averages) continue;
                const int32_t old = (flags & A_INIT) ? 0 : ramRead16(r, address + 16u + i * 2u);
                tap[i] = (old + tap[i] + 1) >> 1;
                ramWrite16(r, address + 16u + i * 2u, (int16_t)tap[i]);
            }
            for (uint32_t done = 0; done < s_count; done += 16) {
                for (int i = 0; i < 8; ++i) x[8 + i] = dmemRead(dmem + done + i * 2u);
                for (int n = 0; n < 8; ++n) {
                    int64_t acc = 0x4000;
                    for (int k = 0; k < 8; ++k) acc += (int64_t)tap[k] * x[8 + n - k];
                    dmemWrite(dmem + done + n * 2u, clamp16(acc >> 15));
                }
                for (int i = 0; i < 8; ++i) x[i] = x[8 + i];
            }
            for (int i = 0; i < 8; ++i) ramWrite16(r, address + i * 2u, (int16_t)x[i]);
            break;
        }
        case 0x01: adpcm(r, flags, address, (flags & 0x04u) != 0); break;
        case 0x02: clearBuffer(w0 & 0xFFFFu, w1 & 0xFFFu); break;
        case 0x04: {                                                                     // ADDMIXER
            const uint32_t count = (w0 >> 12) & 0xFF0u, from = w1 >> 16, to = w1 & 0xFFFFu;
            for (uint32_t i = 0; i < count; i += 2) dmemWrite(to + i, clamp16(dmemRead(to + i) + dmemRead(from + i)));
            break;
        }
        case 0x05: resample(r, flags, w0 & 0xFFFFu, address); break;
        case 0x06: resampleHold(w0 & 0xFFFFu, w1 & 0xFFFFu); break;
        case 0x08: g_au.in = (uint16_t)w0; g_au.out = (uint16_t)(w1 >> 16); g_au.count = (uint16_t)w1; break;
        case 0x0A:                                                                       // DMEMMOVE: de 16 en 16 bytes (o de 2 en 2)
            for (uint32_t i = 0; i < alignUp(w1 & 0xFFFFu, g_neadSig == kNeadMoveDeDos ? 2 : 16); ++i) g_dmem[((w1 >> 16) + i) & kDmemMask] = g_dmem[((w0 & 0xFFFFu) + i) & kDmemMask];
            break;
        case 0x0B: {                                                                     // LOADADPCM
            const uint32_t bytes = std::min<uint32_t>(w0 & 0xFFFFu, sizeof(g_au.book));
            for (uint32_t i = 0; i < bytes / 2; ++i) g_au.book[i] = ramRead16(r, address + i * 2u);
            break;
        }
        case 0x0C: {                                                                     // MIXER (de 32 en 32 bytes)
            const uint32_t count = alignUp((w0 >> 12) & 0xFF0u, 32), from = w1 >> 16, to = w1 & 0xFFFFu;
            const int32_t gain = (int16_t)w0;
            for (uint32_t i = 0; i < count; i += 2)
                dmemWrite(to + i, clamp16(((int64_t)dmemRead(to + i) * 0x7FFF + (int64_t)dmemRead(from + i) * gain + 0x4000) >> 15));
            break;
        }
        case 0x0D:                                                                       // INTERLEAVE
            if (w0 & 0x00FFFFFFu) {  // forma posterior: el propio comando trae tamano y destino
                const uint16_t out = g_au.out, count = g_au.count;
                g_au.out = (uint16_t)w0; g_au.count = (uint16_t)((w0 >> 12) & 0xFF0u);
                interleave(w1 >> 16, w1 & 0xFFFFu);
                g_au.out = out; g_au.count = count;
            } else if (g_au.count) interleave(w1 >> 16, w1 & 0xFFFFu);
            break;
        case 0x0E: {                                                                     // HILOGAIN o filtro de polos
            // Majora's Mask lo usa como ganancia Q4.4: la segunda palabra es un bufer de la memoria de trabajo en la
            // mitad alta (queda fuera de la RDRAM), no una direccion. Como filtro escribia ademas en el bufer de entrada
            if (!(w1 & 0xFFFFu) && w1 >= 0x00800000u && w1 < 0x10000000u) {
                const int32_t gain = (int8_t)(w0 >> 16);
                const uint32_t count = alignUp(w0 & 0xFFFu, 32), at = w1 >> 16;
                for (uint32_t i = 0; i < count; i += 2) dmemWrite(at + i, clamp16(((int32_t)dmemRead(at + i) * gain) >> 4));
                break;
            }
            static int16_t s_filterTable[8] = {};
            if (flags == 2) {
                for (int i = 0; i < 8; ++i) s_filterTable[i] = ramRead16(r, address + i * 2u);
            } else {
                const uint32_t count = alignUp(w0 & 0xFFFFu, 16);
                int32_t prev2 = (flags & A_INIT) ? 0 : ramRead16(r, address + 4u);
                int32_t prev1 = (flags & A_INIT) ? 0 : ramRead16(r, address + 6u);
                for (uint32_t done = 0; done < count; done += 16) {
                    int32_t inS[8];
                    int16_t outS[8];
                    for (int i = 0; i < 8; ++i) inS[i] = dmemRead(g_au.in + done + i * 2u);
                    for (int i = 0; i < 8; ++i) {
                        int64_t acc = (int64_t)inS[i] * s_filterTable[0] + (int64_t)prev2 * s_filterTable[6] + (int64_t)prev1 * s_filterTable[7];
                        for (int k = 0; k < i; ++k) acc += (int64_t)inS[k] * s_filterTable[i - k];
                        outS[i] = clamp16(acc >> 15);
                    }
                    prev2 = outS[6]; prev1 = outS[7];
                    for (int i = 0; i < 8; ++i) dmemWrite(g_au.in + done + i * 2u, outS[i]);
                }
                ramWrite16(r, address + 4u, (int16_t)prev2);
                ramWrite16(r, address + 6u, (int16_t)prev1);
            }
            break;
        }
        case 0x0F: g_au.loop = address; break;
        case 0x10: {                                                                     // copia de bloques
            uint32_t blocks = (w0 >> 16) & 0xFFu, from = w0 & 0xFFFFu, to = w1 >> 16;
            const uint32_t size = alignUp(w1 & 0xFFFFu, 0x20);
            do {
                for (uint32_t i = 0; i < size; ++i) g_dmem[(to + i) & kDmemMask] = g_dmem[(from + i) & kDmemMask];
                from += size; to += size;
            } while (blocks > 1 && --blocks);
            break;
        }
        case 0x11: {                                                                     // una muestra de cada dos
            const uint32_t count = w0 & 0xFFFFu, from = w1 >> 16, to = w1 & 0xFFFFu;
            for (uint32_t i = 0; i < count; ++i) dmemWrite(to + i * 2u, dmemRead(from + i * 4u));
            break;
        }
        case 0x12:                                                                       // ENVSETUP1
            g_au.envValue[2] = (uint16_t)((w0 >> 8) & 0xFF00u); g_au.envStep[2] = g_neadSig == kNeadMarioKart ? (uint16_t)0 : (uint16_t)w0;
            g_au.envStep[0] = (uint16_t)(w1 >> 16); g_au.envStep[1] = (uint16_t)w1;
            break;
        case 0x13: envMixerNead(w0, w1); break;
        case 0x14: case 0x15: {                                                          // LOADBUFF / SAVEBUFF
            const uint32_t count = alignUp((w0 >> 12) & 0xFFFu, 8), dmem = w0 & 0xFFFu;
            if ((w0 >> 24) == 0x14) loadBlock(r, address, dmem, count);
            else saveBlock(r, address, dmem, count);
            break;
        }
        case 0x16: g_au.envValue[0] = (uint16_t)(w1 >> 16); g_au.envValue[1] = (uint16_t)w1; break;  // ENVSETUP2
        case 0x18: {                                                                     // ganancia Q4.4
            const int32_t gain = (int32_t)((w0 >> 16) & 0xFFu);
            const uint32_t count = w0 & 0xFFFFu, at = w1 >> 16;
            for (uint32_t i = 0; i < count; i += 2) dmemWrite(at + i, clamp16(((int32_t)dmemRead(at + i) * gain) >> 4));
            break;
        }
        // DUPLICATE: Zelda lo pide como 0x09 (ondas sinteticas de los sonidos de menu); sin el, el resto del bufer
        // era basura y sonaba un zumbido. Las demas NEAD no emiten 0x09 o lo usan sin operandos
        case 0x09: if ((w1 & 0xFFFFu) != 0x80u) break; [[fallthrough]];
        case 0x1A: {                                                                     // duplicar un bloque de 128 bytes
            const uint32_t from = w0 & 0xFFFFu;
            uint32_t to = w1 >> 16;
            for (uint32_t n = 0; n < ((w0 >> 16) & 0xFFu); ++n, to += 128)
                for (uint32_t i = 0; i < 128; ++i) g_dmem[(to + i) & kDmemMask] = g_dmem[(from + i) & kDmemMask];
            break;
        }
        default: return false;
    }
    return true;
}

// ---- Salida: anillo sin bloqueos (un productor, un consumidor) y AAudio ----------------------
constexpr uint32_t kRingFrames = 1u << 14;     // ~0,5 s a 32 kHz
constexpr uint32_t kCushionFrames = 768;      // colchon que no se le cuenta al juego (~32 ms)
uint32_t g_ring[kRingFrames];                  // trama = izquierdo (bajo) | derecho (alto)
std::atomic<uint32_t> g_head{ 0 }, g_tail{ 0 };
std::atomic<uint32_t> g_lastPush{ 0 };    // tramas del ultimo bufer entregado
std::atomic<uint32_t> g_rate{ 32000 }, g_deviceRate{ 0 }, g_peak{ 0 };
std::atomic<uint64_t> g_clipped{ 0 };
std::atomic<uint64_t> g_framesIn{ 0 }, g_framesOut{ 0 }, g_silent{ 0 }, g_dropped{ 0 };
std::atomic<bool> g_restart{ false }, g_paused{ false };
std::atomic<bool> g_dropQueued{ false };  // al reanudar: el consumidor descarta lo acumulado
bool g_closed = false;                    // flujo cerrado a proposito (app detenida); g_streamMutex
std::atomic<int32_t> g_gain{ 256 };  // volumen en 1/256
std::mutex g_streamMutex;
AAudioStream* g_stream = nullptr;
uint32_t g_streamRate = 0;
uint64_t g_retryAt = 0;

aaudio_data_callback_result_t dataCallback(AAudioStream*, void*, void* audio, int32_t frames) {
    static double s_phase = 0.0;   // solo este hilo
    static bool s_started = false;
    static int32_t s_waited = 0;
    auto* out = static_cast<uint32_t*>(audio);
    const uint32_t device = g_deviceRate.load(std::memory_order_relaxed);
    const double step = device ? (double)g_rate.load(std::memory_order_relaxed) / device : 1.0;
    uint32_t tail = g_tail.load(std::memory_order_relaxed);
    const uint32_t head = g_head.load(std::memory_order_acquire);
    if (g_dropQueued.exchange(false, std::memory_order_relaxed)) { tail = head; s_started = false; }  // solo este hilo mueve tail
    // Arrancar (o volver tras un corte) con el colchon y un bufer mas: la consola siempre tiene uno sonando y otro
    // esperando, y AI_LEN solo cuenta el primero. Arrancando con uno solo, Star Soldier se quedaba generando su minimo y
    // cortando en cada cuadro. Si el segundo no llega en 100 ms (el juego espera a que suene el primero), se arranca igual
    if (!s_started && head - tail >= kCushionFrames) {
        s_waited += frames;
        if (head - tail >= kCushionFrames + g_lastPush.load(std::memory_order_relaxed) || s_waited > (int32_t)(device / 10u)) s_started = true;
    }
    if (s_started) s_waited = 0;
    int32_t i = 0;
    for (; i < frames && s_started && head != tail; ++i) {
        const uint32_t a = g_ring[tail & (kRingFrames - 1)];
        if (step != 1.0 && head - tail >= 2) {  // otra frecuencia: interpolacion lineal entre dos tramas (sin escalones)
            const uint32_t b = g_ring[(tail + 1) & (kRingFrames - 1)];
            const int32_t f = (int32_t)(s_phase * 256.0);
            const int32_t l = (int16_t)(a & 0xFFFF) + ((((int16_t)(b & 0xFFFF)) - (int16_t)(a & 0xFFFF)) * f >> 8);
            const int32_t r = (int16_t)(a >> 16) + ((((int16_t)(b >> 16)) - (int16_t)(a >> 16)) * f >> 8);
            out[i] = (uint32_t)(uint16_t)l | ((uint32_t)(uint16_t)r << 16);
        } else {
            out[i] = a;
        }
        s_phase += step;
        while (s_phase >= 1.0 && tail != head) { s_phase -= 1.0; ++tail; }
    }
    g_tail.store(tail, std::memory_order_release);
    const int32_t gain = g_gain.load(std::memory_order_relaxed);
    if (gain < 256) {
        auto* pcm = reinterpret_cast<int16_t*>(out);
        for (int32_t k = 0; k < i * 2; ++k) pcm[k] = (int16_t)((pcm[k] * gain) >> 8);
    }
    g_framesOut.fetch_add((uint64_t)i, std::memory_order_relaxed);
    if (i < frames) {
        std::memset(out + i, 0, (size_t)(frames - i) * 4);
        g_silent.fetch_add((uint64_t)(frames - i), std::memory_order_relaxed);
        s_started = false;  // volver a acumular el colchon
    }
    return AAUDIO_CALLBACK_RESULT_CONTINUE;
}

void errorCallback(AAudioStream*, void*, aaudio_result_t) { g_restart.store(true); }  // p. ej. cambio de auriculares

uint64_t nowMs() {
    timespec ts{};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

// Abre (o reabre) el flujo. Requiere g_streamMutex; nunca se llama desde un callback de AAudio.
void ensureStreamLocked() {
    const uint32_t rate = g_rate.load();
    if (g_closed) return;  // un hilo del juego rezagado no reabre el altavoz en segundo plano
    if (g_stream && !g_restart.load() && g_streamRate == rate) return;
    if (nowMs() < g_retryAt) return;
    if (g_stream) { AAudioStream_requestStop(g_stream); AAudioStream_close(g_stream); g_stream = nullptr; }
    g_restart.store(false);
    AAudioStreamBuilder* builder = nullptr;
    if (AAudio_createStreamBuilder(&builder) != AAUDIO_OK) { g_retryAt = nowMs() + 2000; return; }
    AAudioStreamBuilder_setFormat(builder, AAUDIO_FORMAT_PCM_I16);
    AAudioStreamBuilder_setChannelCount(builder, 2);
#if defined(N64_QUEST) || defined(N64_WINDOWS)
    // El convertidor de frecuencia del audioserver de Meta se cae (ubsan mul-overflow en SincResamplerStereo) con
    // frecuencias raras como 32006 Hz: se pide la nativa del visor y la conversion la hace el callback
    AAudioStreamBuilder_setSampleRate(builder, 48000);
#else
    AAudioStreamBuilder_setSampleRate(builder, (int32_t)rate);
#endif
    AAudioStreamBuilder_setPerformanceMode(builder, AAUDIO_PERFORMANCE_MODE_LOW_LATENCY);
    AAudioStreamBuilder_setDataCallback(builder, dataCallback, nullptr);
    AAudioStreamBuilder_setErrorCallback(builder, errorCallback, nullptr);
    const aaudio_result_t opened = AAudioStreamBuilder_openStream(builder, &g_stream);
    AAudioStreamBuilder_delete(builder);
    if (opened != AAUDIO_OK) {
        AUD_LOGI("AAudio: no se pudo abrir el flujo (%s)", AAudio_convertResultToText(opened));
        g_stream = nullptr; g_retryAt = nowMs() + 2000; return;
    }
    g_streamRate = rate;
    g_deviceRate.store((uint32_t)AAudioStream_getSampleRate(g_stream));
    const aaudio_result_t started = g_paused.load() ? AAUDIO_OK : AAudioStream_requestStart(g_stream);
    AUD_LOGI("AAudio: flujo abierto a %u Hz (pedido %u Hz), inicio=%s", g_deviceRate.load(), rate, AAudio_convertResultToText(started));
}

// ---- n_audio (Rare y otros) ------------------------------------------------------------------
// Comparte los codigos de la ABI1, pero cada comando lleva sus parametros, las direcciones son fisicas y los
// buferes de la memoria de trabajo son fijos: 184 muestras por tarea
constexpr uint32_t kNaCount = 0x170;  // bytes por canal
constexpr uint32_t kNaMain = 0x4F0, kNaMain2 = 0x660, kNaDryLeft = 0x9D0, kNaDryRight = 0xB40, kNaWetLeft = 0xCB0,
                   kNaWetRight = 0xE20;

// Mezcla la voz en los canales seco y de reverberacion con una rampa lineal de volumen por muestra
void envMixerLinear(uint8_t* r, uint32_t flags, uint32_t stateAddr) {
    int32_t value[2], step[2], target[2];
    int32_t dry, wet;
    if (flags & A_INIT) {
        for (int c = 0; c < 2; ++c) { value[c] = g_au.volume[c] * 65536; step[c] = g_au.rampRate[c] / 8; target[c] = g_au.target[c] * 65536; }
        dry = g_au.dry; wet = g_au.wet;
    } else {
        wet = ramRead16(r, stateAddr); dry = ramRead16(r, stateAddr + 2u);
        for (int c = 0; c < 2; ++c) {
            target[c] = ramRead16(r, stateAddr + 4u + c * 2u) * 65536;
            step[c] = ramRead32(r, stateAddr + 8u + c * 4u);
            value[c] = ramRead32(r, stateAddr + 16u + c * 4u);
        }
    }
    const uint32_t buffers[4] = { kNaDryLeft, kNaDryRight, kNaWetLeft, kNaWetRight };
    for (uint32_t i = 0; i < kNaCount / 2; ++i) {
        int32_t volume[2];
        for (int c = 0; c < 2; ++c) {
            int64_t next = (int64_t)value[c] + step[c];
            if (step[c] <= 0 ? next <= target[c] : next >= target[c]) { next = target[c]; step[c] = 0; }
            value[c] = (int32_t)next;
            volume[c] = value[c] >> 16;
        }
        const int32_t gains[4] = { clamp16(((int64_t)volume[0] * dry + 0x4000) >> 15), clamp16(((int64_t)volume[1] * dry + 0x4000) >> 15),
                                   clamp16(((int64_t)volume[0] * wet + 0x4000) >> 15), clamp16(((int64_t)volume[1] * wet + 0x4000) >> 15) };
        const int32_t sample = voiceSample(dmemRead(kNaMain + i * 2u));
        for (int b = 0; b < 4; ++b) {
            const uint32_t at = buffers[b] + i * 2u;
            dmemWrite(at, clamp16(dmemRead(at) + (((int64_t)sample * gains[b]) >> 15)));
        }
    }
    ramWrite16(r, stateAddr, (int16_t)wet); ramWrite16(r, stateAddr + 2u, (int16_t)dry);
    for (int c = 0; c < 2; ++c) {
        ramWrite16(r, stateAddr + 4u + c * 2u, (int16_t)(target[c] >> 16));
        ramWrite32(r, stateAddr + 8u + c * 4u, step[c]);
        ramWrite32(r, stateAddr + 16u + c * 4u, value[c]);
    }
}

// Variante comun (Banjo-Kazooie, GoldenEye) y la de Donkey Kong 64 (0x07 / 0x08 tambien mezclan). La
// decodificacion MP3 de algunos juegos posteriores no esta: esas voces quedan mudas
void runNAudioCommand(uint8_t* r, uint32_t w0, uint32_t w1) {
    const uint32_t op = w0 >> 24, flags = (w0 >> 16) & 0xFFu;
    switch (op) {
        case 0x01:                                                                         // ADPCM
            g_au.in = (uint16_t)(((w1 >> 12) & 0xFu) + kNaMain);
            g_au.out = (uint16_t)((w1 & 0xFFFu) + kNaMain);
            g_au.count = (uint16_t)((w1 >> 16) & 0xFFFu);
            adpcm(r, w1 >> 28, w0 & kRdramMask);
            break;
        case 0x02: clearBuffer((w0 + kNaMain) & 0xFFFFu, w1 & 0xFFFu); break;             // CLEARBUFF
        case 0x03: g_au.volume[1] = (int16_t)w0; envMixerLinear(r, flags, w1 & kRdramMask); break;  // ENVMIXER
        case 0x04: case 0x06: {                                                            // LOADBUFF / SAVEBUFF
            const uint32_t count = alignUp((w0 >> 12) & 0xFFFu, 8), dmem = ((w0 & 0xFFFu) + kNaMain) & ~3u;
            const uint32_t address = w1 & kRdramMask & ~7u;
            if (op == 0x04) loadBlock(r, address, dmem, count);
            else saveBlock(r, address, dmem, count);
            break;
        }
        case 0x05:                                                                         // RESAMPLE
            g_au.in = (uint16_t)(((w1 >> 2) & 0xFFFu) + kNaMain);
            g_au.out = (uint16_t)((w1 & 3u) ? kNaMain2 : kNaMain);
            g_au.count = kNaCount;
            resample(r, w1 >> 30, (w1 >> 14) & 0xFFFFu, w0 & kRdramMask);
            break;
        case 0x09:                                                                         // SETVOL
            if (flags & A_VOL) {
                if (flags & A_LEFT) { g_au.volume[0] = (int16_t)w0; g_au.dry = (int16_t)(w1 >> 16); g_au.wet = (int16_t)w1; }
                else { g_au.target[1] = (int16_t)w0; g_au.rampRate[1] = (int32_t)w1; }
            } else { g_au.target[0] = (int16_t)w0; g_au.rampRate[0] = (int32_t)w1; }
            break;
        case 0x0A: dmemMove((w0 + kNaMain) & 0xFFFFu, ((w1 >> 16) + kNaMain) & 0xFFFFu, w1 & 0xFFFFu); break;  // DMEMMOVE
        case 0x0B: {                                                                       // LOADADPCM
            const uint32_t bytes = std::min<uint32_t>(w0 & 0xFFFFu, sizeof(g_au.book)), from = w1 & kRdramMask;
            for (uint32_t i = 0; i < bytes / 2; ++i) g_au.book[i] = ramRead16(r, from + i * 2u);
            break;
        }
        case 0x07: case 0x08:                                                              // MIXER (Donkey Kong 64)
        case 0x0C: {                                                                       // MIXER
            const uint32_t from = (w1 >> 16) + kNaMain, to = (w1 & 0xFFFFu) + kNaMain;
            const int32_t gain = (int16_t)w0;
            for (uint32_t i = 0; i < kNaCount; i += 2)
                dmemWrite(to + i, clamp16(dmemRead(to + i) + ((dmemRead(from + i) * gain) >> 15)));
            break;
        }
        case 0x0D:                                                                         // INTERLEAVE
            g_au.out = kNaMain; g_au.count = kNaCount;
            interleave(kNaDryLeft, kNaDryRight);
            break;
        case 0x0E:                                                                         // parte baja de la rampa derecha
            g_au.rampRate[1] = (int32_t)(((uint32_t)g_au.rampRate[1] & 0xFFFF0000u) | (w1 & 0xFFFFu));
            break;
        case 0x0F: g_au.loop = w1 & kRdramMask; break;                                     // SETLOOP
        case 0x00: break;
        default:
            if (g_unknown++ < 8) AUD_LOGI("Audio HLE: comando n_audio desconocido %08X %08X", w0, w1);
            break;
    }
}

// n_audio se reconoce porque comparte los codigos de la ABI1 pero lleva los parametros en el comando. En la
// ABI1, cargar y guardar bufer (0x04 / 0x06) solo usan la direccion: su primera palabra es el codigo a secas
bool isNAudioList(const uint8_t* r, uint32_t list, uint32_t size) {
    for (uint32_t off = 0; off + 8 <= size; off += 8) {
        const uint32_t w0 = (uint32_t)ramRead32(r, list + off), op = w0 >> 24;
        if ((op == 0x04u || op == 0x06u) && (w0 & 0x00FFFFFFu) != 0) return true;
    }
    return false;
}

// Lista de ordenes de la ABI1 (libultra)
void runAbi1List(uint8_t* rdram, uint32_t list, uint32_t size) {
    for (uint32_t off = 0; off + 8 <= size; off += 8) {
        const uint32_t w0 = (uint32_t)ramRead32(rdram, list + off), w1 = (uint32_t)ramRead32(rdram, list + off + 4);
        const uint32_t op = w0 >> 24, flags = (w0 >> 16) & 0xFFu;
        ++g_commands;
        switch (op) {
            case 0x00: break;                                                              // A_SPNOOP
            case 0x01: adpcm(rdram, flags, resolve(w1)); break;                            // A_ADPCM
            case 0x02: clearBuffer(w0 & 0xFFFFu, w1 & 0xFFFFu); break;                     // A_CLEARBUFF
            case 0x03:                                                                       // A_ENVMIXER
                if (g_linearRamps) envMixerRamp(rdram, flags, resolve(w1));
                else envMixer(rdram, flags, resolve(w1));
                break;
            case 0x04: loadBuffer(rdram, resolve(w1)); break;                              // A_LOADBUFF
            case 0x05: resample(rdram, flags, w0 & 0xFFFFu, resolve(w1)); break;           // A_RESAMPLE
            case 0x06: saveBuffer(rdram, resolve(w1)); break;                              // A_SAVEBUFF
            case 0x07: g_au.segment[(w1 >> 24) & 0x0Fu] = w1 & 0x00FFFFFFu; break;         // A_SEGMENT
            case 0x08:                                                                     // A_SETBUFF
                if (flags & A_AUX) { g_au.dryRight = (uint16_t)w0; g_au.wetLeft = (uint16_t)(w1 >> 16); g_au.wetRight = (uint16_t)w1; }
                else { g_au.in = (uint16_t)w0; g_au.out = (uint16_t)(w1 >> 16); g_au.count = (uint16_t)w1; }
                break;
            case 0x09:                                                                     // A_SETVOL
                if (flags & A_AUX) { g_au.dry = (int16_t)w0; g_au.wet = (int16_t)w1; }
                else {
                    const int c = (flags & A_LEFT) ? 0 : 1;
                    if (flags & A_VOL) g_au.volume[c] = (int16_t)w0;
                    else { g_au.target[c] = (int16_t)w0; g_au.rate[c] = (int32_t)w1; }
                }
                break;
            // El microcodigo de las rampas lineales copia de 16 en 16 bytes; en el otro no esta comprobado
            case 0x0A: dmemMove(w0 & 0xFFFFu, w1 >> 16, g_linearRamps ? alignUp(w1 & 0xFFFFu, 16) : w1 & 0xFFFFu); break;  // A_DMEMMOVE
            case 0x0B: {                                                                   // A_LOADADPCM
                const uint32_t bytes = std::min<uint32_t>(w0 & 0xFFFFu, sizeof(g_au.book)), from = resolve(w1);
                for (uint32_t i = 0; i < bytes / 2; ++i) g_au.book[i] = ramRead16(rdram, from + i * 2u);
                break;
            }
            case 0x0C: mixer((int16_t)w0, w1 >> 16, w1 & 0xFFFFu); break;                  // A_MIXER
            case 0x0D: interleave(w1 >> 16, w1 & 0xFFFFu); break;                          // A_INTERLEAVE
            case 0x0E: poleFilter(rdram, flags, (int16_t)w0, resolve(w1)); break;          // A_POLEF
            case 0x0F: g_au.loop = resolve(w1); break;                                     // A_SETLOOP
            default:                                                                       // otro microcodigo de audio
                if (g_unknown++ == 0) AUD_LOGI("Audio HLE: comando 0x%02X no pertenece a la ABI1; tarea omitida", op);
                return;
        }
    }
}

// Hay dos versiones de la ABI1 con las mismas ordenes: en la de Super Mario 64 las rampas de volumen multiplican y en la de
// GoldenEye suman, y ademas redondean el mezclador y DMEMMOVE de otra forma. Se le pregunta al microcodigo del propio
// juego: se ejecuta una mezcla corta sobre una copia de la memoria y solo se usa la segunda forma si la traduccion
// reproduce lo que el saca
bool linearRamps(const uint8_t* rdram) {
    const uint32_t base = probeBase();
    std::vector<uint8_t> micro(rdram, rdram + 0x800000u), ours;
    for (uint32_t i = 0; i < 0x200u; ++i) ramWrite16(micro.data(), base + 0x1000u + i * 2u, (int16_t)(0x2000 + (i & 31u) * 0x200));
    for (uint32_t i = 0; i < 40u; ++i) ramWrite16(micro.data(), base + 0x2000u + i * 2u, 0);
    std::vector<uint32_t> commands;
    auto add = [&](uint32_t w0, uint32_t w1) { commands.push_back(w0); commands.push_back(w1); };
    add(0x07000000u, 0u);
    add(0x02000440u, 0x500u);                                                  // canales a cero
    add(0x08000000u, 0x00000040u); add(0x04000000u, base + 0x1000u);           // voz de 32 muestras
    add(0x08000000u, 0x04400040u); add(0x08080580u, 0x06C00800u);
    add(0x09061000u, 0u); add(0x09046000u, 0u);                                // volumenes
    add(0x09027000u, 0x04000000u); add(0x09001000u, 0xF8000000u);              // una rampa sube y otra baja
    add(0x09087FFFu, 0x00004000u);
    add(0x03090000u, base + 0x2000u); add(0x03080000u, base + 0x2000u);
    add(0x0C005A82u, 0x04400580u);                                             // mezclador
    add(0x0A000440u, 0x06C00024u);                                             // DMEMMOVE de 36 bytes
    const uint32_t buffers[4] = { 0x440u, 0x580u, 0x6C0u, 0x800u };
    for (uint32_t i = 0; i < 4u; ++i) { add(0x08000000u, (buffers[i] << 16) | 0x40u); add(0x06000000u, base + 0x3000u + i * 0x40u); }
    ours = micro;
    probeRun(micro, base, commands);
    for (uint32_t i = 0; i < commands.size(); ++i) ramWrite32(ours.data(), base + i * 4u, (int32_t)commands[i]);

    const AudioState state = g_au;
    const std::vector<uint8_t> work(g_dmem, g_dmem + sizeof(g_dmem));
    g_linearRamps = true; g_voiceGain = 256;
    runAbi1List(ours.data(), base, (uint32_t)commands.size() * 4u);
    g_voiceGain = 205;
    g_au = state;
    std::memcpy(g_dmem, work.data(), sizeof(g_dmem));
    std::memset(g_blocks + (base >> 3), 0, 0x4000u >> 3);

    bool same = true;
    for (uint32_t i = 0; i < 0x80u && same; ++i)
        same = ramRead16(micro.data(), base + 0x3000u + i * 2u) == ramRead16(ours.data(), base + 0x3000u + i * 2u);
    return same;
}

}  // namespace

// Voces en MP3 (Conker, Perfect Dark...): la traduccion de n_audio no las decodifica y esos juegos necesitan su microcodigo
// emulado. Se reconocen por la orden MP3 (0x07 con el indice en la primera palabra y una direccion de RAM en la segunda); el
// MIXER de Donkey Kong 64 usa el mismo codigo, pero con dos desplazamientos de la memoria de trabajo, menores de 0x1000
bool audio_hle_needs_rsp(const uint8_t* rdram, uint32_t dataPtr, uint32_t dataSize) {
    static std::atomic<bool> s_mp3{ false };
    if (s_mp3.load(std::memory_order_relaxed)) return true;
    const uint32_t list = dataPtr & kRdramMask;
    if (!rdram || !dataSize || dataSize > 0x20000u || list + dataSize > 0x00800000u) return false;
    if (!isNAudioList(rdram, list, dataSize)) return false;
    for (uint32_t off = 0; off + 8 <= dataSize; off += 8) {
        const uint32_t w0 = (uint32_t)ramRead32(rdram, list + off), w1 = (uint32_t)ramRead32(rdram, list + off + 4);
        if ((w0 >> 24) == 0x07u && (w0 & 0x00FFFFFFu) < 0x20u && w1 < 0x00800000u && (w1 & 0xFFFFu) >= 0x1000u) {
            s_mp3 = true;
            AUD_LOGI("Audio HLE: el juego usa voces MP3, se emula su microcodigo de audio");
            return true;
        }
    }
    return false;
}

void audio_hle_run_task(uint8_t* rdram, uint32_t dataPtr, uint32_t dataSize) {
    std::lock_guard<std::mutex> lock(g_taskMutex);
    const uint32_t list = dataPtr & kRdramMask;
    if (!rdram || !dataSize || dataSize > 0x20000u || list + dataSize > 0x00800000u) return;
    ++g_tasks;
    findResampleFilter(rdram, rcp_hle_read_dmem(0xFD8u) & kRdramMask);
    if (isNeadList(rdram, list, dataSize)) {
        g_neadSig = (uint32_t)ramRead32(rdram, ((rcp_hle_read_dmem(0xFD8u) & kRdramMask) + 0x10u) & kRdramMask);  // datos del microcodigo
        static bool s_logged = false;
        if (!s_logged) { s_logged = true; AUD_LOGI("Audio HLE: microcodigo de segunda generacion (NEAD)"); }
        for (uint32_t off = 0; off + 8 <= dataSize; off += 8) {
            ++g_commands;
            runNeadCommand(rdram, (uint32_t)ramRead32(rdram, list + off), (uint32_t)ramRead32(rdram, list + off + 4));
        }
        return;
    }
    // Una vez reconocido, todas las listas del juego son n_audio (algunas no cargan ni guardan nada)
    static bool s_nAudio = false;
    if (s_nAudio || isNAudioList(rdram, list, dataSize)) {
        if (!s_nAudio) { s_nAudio = true; AUD_LOGI("Audio HLE: microcodigo n_audio"); }
        for (uint32_t off = 0; off + 8 <= dataSize; off += 8) {
            ++g_commands;
            runNAudioCommand(rdram, (uint32_t)ramRead32(rdram, list + off), (uint32_t)ramRead32(rdram, list + off + 4));
        }
        return;
    }
    static uint32_t s_data = ~0u;
    const uint32_t data = rcp_hle_read_dmem(0xFD8u) & kRdramMask;
    if (data != s_data) {
        s_data = data;
        g_linearRamps = linearRamps(rdram);
        AUD_LOGI("Audio HLE: mezclador de la primera generacion con rampas %s", g_linearRamps ? "lineales" : "exponenciales");
    }
    runAbi1List(rdram, list, dataSize);
}

void audio_out_set_rate(uint32_t hz) {
    if (hz >= 4000 && hz <= 96000) g_rate.store(hz);
}

void audio_out_push(const uint8_t* rdram, uint32_t paddr, uint32_t bytes) {
    const uint32_t start = paddr & kRdramMask;
    if (!rdram || !bytes || bytes > 0x40000u || start + bytes > 0x00800000u) return;
    { std::lock_guard<std::mutex> lock(g_streamMutex); ensureStreamLocked(); }
    uint32_t head = g_head.load(std::memory_order_relaxed);
    const uint32_t tail = g_tail.load(std::memory_order_acquire);
    uint32_t peak = g_peak.load(std::memory_order_relaxed);
    uint64_t clipped = 0;
    const uint32_t frames = bytes / 4;
    uint32_t written = 0;
    for (; written < frames && head - tail < kRingFrames; ++written, ++head) {
        const int16_t l = (int16_t)((ramRead16(rdram, start + written * 4u) * 215) >> 8), rr = (int16_t)((ramRead16(rdram, start + written * 4u + 2u) * 215) >> 8);
        g_ring[head & (kRingFrames - 1)] = (uint32_t)(uint16_t)softLimit(l) | ((uint32_t)(uint16_t)softLimit(rr) << 16);
        peak = std::max<uint32_t>(peak, (uint32_t)std::max(l < 0 ? -(int)l : (int)l, rr < 0 ? -(int)rr : (int)rr));
        clipped += (l >= 32767 || l <= -32768) + (rr >= 32767 || rr <= -32768);
    }
    g_head.store(head, std::memory_order_release);
    g_lastPush.store(written, std::memory_order_relaxed);
    g_peak.store(peak, std::memory_order_relaxed);
    g_framesIn += written;
    g_clipped += clipped;
    g_dropped += frames - written;
}

// Como el registro AI_LEN: el juego lo usa para decidir cuantas muestras generar, asi se ajusta al altavoz
uint32_t audio_out_pending_bytes(void) {
    const uint32_t queued = g_head.load(std::memory_order_acquire) - g_tail.load(std::memory_order_acquire);
    return queued > kCushionFrames ? std::min<uint32_t>((queued - kCushionFrames) * 4u, 0x3FFF8u) : 0u;
}

void audio_out_set_volume(int percent) {
    // Curva cuadratica: el oido percibe el volumen de forma logaritmica
    const int p = std::max(0, std::min(100, percent));
    g_gain.store((p * p * 256) / 10000);
}

void audio_out_set_paused(bool paused) {
    std::lock_guard<std::mutex> lock(g_streamMutex);
    g_paused.store(paused);
    if (!paused) { g_closed = false; g_dropQueued.store(true); }  // lo acumulado sonaria con retraso: se descarta
    if (!g_stream) return;
    if (paused) AAudioStream_requestPause(g_stream);
    else AAudioStream_requestStart(g_stream);
}

void audio_out_close(void) {
    std::lock_guard<std::mutex> lock(g_streamMutex);
    g_closed = true;
    if (!g_stream) return;
    AAudioStream_requestStop(g_stream);
    AAudioStream_close(g_stream);  // espera a que termine el callback en curso
    g_stream = nullptr; g_streamRate = 0;
    AUD_LOGI("AAudio: flujo cerrado");
}

void audio_hle_take_perf(AudioPerf* out) {
    out->tasks = g_tasks.exchange(0); out->commands = g_commands.exchange(0); out->unknownCommands = g_unknown.load();
    out->framesIn = g_framesIn.exchange(0); out->framesOut = g_framesOut.exchange(0);
    out->silentFrames = g_silent.exchange(0); out->droppedFrames = g_dropped.exchange(0);
    out->peak = g_peak.exchange(0); out->rate = g_rate.load(); out->deviceRate = g_deviceRate.load();
    out->clipped = g_clipped.exchange(0);
}
