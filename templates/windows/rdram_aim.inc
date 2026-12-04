#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>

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