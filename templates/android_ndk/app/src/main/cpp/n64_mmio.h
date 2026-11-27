#ifndef N64_MMIO_H
#define N64_MMIO_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

void n64_mmio_init(const uint8_t* romData, size_t romSize, uint8_t* rdram);
uint32_t n64_mmio_read32(uint32_t paddr);
void n64_mmio_write32(uint32_t paddr, uint32_t val);

static inline uint32_t n64_vaddr_to_paddr(uint32_t vaddr) {
    if (vaddr >= 0x80000000u && vaddr < 0xC0000000u) return vaddr & 0x1FFFFFFFu;
    return vaddr;
}

static inline int n64_is_hw_mmio(uint32_t p) {
    return (p >= 0x04000000u && p < 0x20000000u);
}

static inline int32_t n64_mem_read32(uint8_t* rdram, uint64_t vaddr) {
    uint32_t p = n64_vaddr_to_paddr((uint32_t)vaddr);
    if (!n64_is_hw_mmio(p)) return *(int32_t*)(rdram + (p & 0x007FFFFFu));
    return (int32_t)n64_mmio_read32(p);
}

static inline void n64_mem_write32(uint8_t* rdram, uint64_t vaddr, uint32_t val) {
    uint32_t p = n64_vaddr_to_paddr((uint32_t)vaddr);
    if (!n64_is_hw_mmio(p)) {
        *(uint32_t*)(rdram + (p & 0x007FFFFFu)) = val;
        return;
    }
    n64_mmio_write32(p, val);
}

static inline int16_t n64_mem_read16(uint8_t* rdram, uint64_t vaddr) {
    uint32_t p = n64_vaddr_to_paddr((uint32_t)vaddr);
    if (!n64_is_hw_mmio(p)) return *(int16_t*)(rdram + ((p & 0x007FFFFFu) ^ 2u));
    uint32_t w = n64_mmio_read32(p & ~3u);
    return (int16_t)((p & 2u) ? (w & 0xFFFFu) : (w >> 16));
}

static inline void n64_mem_write16(uint8_t* rdram, uint64_t vaddr, uint16_t val) {
    uint32_t p = n64_vaddr_to_paddr((uint32_t)vaddr);
    if (!n64_is_hw_mmio(p)) {
        *(uint16_t*)(rdram + ((p & 0x007FFFFFu) ^ 2u)) = val;
        return;
    }
    uint32_t aligned = p & ~3u;
    uint32_t w = n64_mmio_read32(aligned);
    if (p & 2u) w = (w & 0xFFFF0000u) | val;
    else w = (w & 0x0000FFFFu) | ((uint32_t)val << 16);
    n64_mmio_write32(aligned, w);
}

static inline int8_t n64_mem_read8(uint8_t* rdram, uint64_t vaddr) {
    uint32_t p = n64_vaddr_to_paddr((uint32_t)vaddr);
    if (!n64_is_hw_mmio(p)) return *(int8_t*)(rdram + ((p & 0x007FFFFFu) ^ 3u));
    uint32_t w = n64_mmio_read32(p & ~3u);
    uint32_t shift = (3u - (p & 3u)) * 8u;
    return (int8_t)((w >> shift) & 0xFFu);
}

static inline void n64_mem_write8(uint8_t* rdram, uint64_t vaddr, uint8_t val) {
    uint32_t p = n64_vaddr_to_paddr((uint32_t)vaddr);
    if (!n64_is_hw_mmio(p)) {
        *(uint8_t*)(rdram + ((p & 0x007FFFFFu) ^ 3u)) = val;
        return;
    }
    uint32_t aligned = p & ~3u;
    uint32_t shift = (3u - (p & 3u)) * 8u;
    uint32_t w = n64_mmio_read32(aligned);
    w = (w & ~(0xFFu << shift)) | ((uint32_t)val << shift);
    n64_mmio_write32(aligned, w);
}

#ifdef __cplusplus
}
#endif

#endif
