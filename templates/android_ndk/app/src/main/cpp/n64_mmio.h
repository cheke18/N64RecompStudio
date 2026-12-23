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

// TLB: paginas que el juego mapea (osMapTLB) en direcciones menores de 0x80000000. Cada entrada de la
// TLB ocupa dos ranuras (pagina par e impar); size 0 = libre. Definidas en main.cpp.
typedef struct { uint32_t start, size, paddr; } N64TlbPage;
#define N64_TLB_PAGES 64
extern N64TlbPage g_n64TlbPages[N64_TLB_PAGES];
extern uint32_t g_n64TlbUsed;  // ranuras a revisar; 0 = nada mapeado

// 1 cuando el juego instala su propio refill de la TLB (vector 0x80000000 distinto del general) y escribe la TLB el mismo:
// una pagina sin mapear la trae su codigo. n64_tlb_miss (mips_interp.cpp) lo ejecuta y da la direccion fisica o 0xFFFFFFFF
extern uint32_t n64_tlb_demand;
extern uint32_t n64_tlb_random_used;  // 1 cuando el juego ejecuta `tlbwr`: solo lo hace un refill propio (libultra usa `tlbwi`)
uint32_t n64_tlb_miss(uint32_t vaddr);

// 1 cuando el juego mapea paginas y ademas atiende los fallos de TLB (OS_EVENT_FAULT): un acceso a datos sin pagina en la
// ventana virtual se le avisa y su gestor la carga (Re-Volt lee sus archivos proyectados en 0x00800000). main.cpp
extern uint32_t n64_data_faults;
uint32_t n64_tlb_data_fault(uint32_t vaddr);

// Direccion fisica de una direccion mapeada, o 0xFFFFFFFF si ninguna pagina la cubre
// Se prueba primero la ultima pagina que sirvio (solo un indice; se comprueba siempre): los juegos enlazados enteros en
// memoria virtual pasan cada acceso por aqui y recorrer 60 ranuras vacias los dejaba a una fraccion de su velocidad
extern uint32_t g_n64TlbLast;
static inline uint32_t n64_tlb_lookup(uint32_t vaddr) {
    const N64TlbPage* last = &g_n64TlbPages[g_n64TlbLast];
    if (vaddr - last->start < last->size) return last->paddr + (vaddr - last->start);
    for (uint32_t i = 0; i < g_n64TlbUsed; ++i) {
        const N64TlbPage* page = &g_n64TlbPages[i];
        if (vaddr - page->start < page->size) { g_n64TlbLast = i; return page->paddr + (vaddr - page->start); }
    }
    return 0xFFFFFFFFu;
}

static inline uint32_t n64_vaddr_to_paddr(uint32_t vaddr) {
    if (vaddr >= 0x80000000u && vaddr < 0xC0000000u) return vaddr & 0x1FFFFFFFu;
    if ((vaddr < 0x80000000u || vaddr >= 0xC0000000u) && g_n64TlbUsed != 0) {  // KUSEG y KSEG2 (Paper Mario: 0xE0200000)
        const uint32_t mapped = n64_tlb_lookup(vaddr);
        if (mapped != 0xFFFFFFFFu) return mapped;
        if (n64_tlb_demand) {
            const uint32_t loaded = n64_tlb_miss(vaddr);
            if (loaded != 0xFFFFFFFFu) return loaded;
        }
        // Por debajo de 4 MiB quedan los punteros nulos y sueltos: esos siguen leyendo ceros
        if (n64_data_faults && vaddr - 0x00400000u < 0x01C00000u) {
            const uint32_t loaded = n64_tlb_data_fault(vaddr);
            if (loaded != 0xFFFFFFFFu) return loaded;
        }
    }
    return vaddr;
}

// Entre el final de la RDRAM (8 MiB) y los registros del RCP no hay nada: las lecturas dan 0 y las escrituras se pierden. Los
// juegos que miden su memoria escribiendo mas alla (Army Men, Acclaim...) no deben ver la RAM repetida y creerla mayor
static inline int n64_is_unmapped_ram_window(uint32_t p) {
    return p >= 0x00800000u && p < 0x04000000u;
}

static inline int n64_is_hw_mmio(uint32_t p) {
    return (p >= 0x04000000u && p < 0x20000000u);
}

static inline int32_t n64_mem_read32(uint8_t* rdram, uint64_t vaddr) {
    uint32_t p = n64_vaddr_to_paddr((uint32_t)vaddr);
    if (n64_is_unmapped_ram_window(p)) return 0;
    if (!n64_is_hw_mmio(p)) return *(int32_t*)(rdram + (p & 0x007FFFFFu));
    return (int32_t)n64_mmio_read32(p);
}

static inline void n64_mem_write32(uint8_t* rdram, uint64_t vaddr, uint32_t val) {
    uint32_t p = n64_vaddr_to_paddr((uint32_t)vaddr);
    if (n64_is_unmapped_ram_window(p)) return;
    if (!n64_is_hw_mmio(p)) {
        *(uint32_t*)(rdram + (p & 0x007FFFFFu)) = val;
        return;
    }
    n64_mmio_write32(p, val);
}

static inline int16_t n64_mem_read16(uint8_t* rdram, uint64_t vaddr) {
    uint32_t p = n64_vaddr_to_paddr((uint32_t)vaddr);
    if (n64_is_unmapped_ram_window(p)) return 0;
    if (!n64_is_hw_mmio(p)) return *(int16_t*)(rdram + ((p & 0x007FFFFFu) ^ 2u));
    uint32_t w = n64_mmio_read32(p & ~3u);
    return (int16_t)((p & 2u) ? (w & 0xFFFFu) : (w >> 16));
}

static inline void n64_mem_write16(uint8_t* rdram, uint64_t vaddr, uint16_t val) {
    uint32_t p = n64_vaddr_to_paddr((uint32_t)vaddr);
    if (n64_is_unmapped_ram_window(p)) return;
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
    if (n64_is_unmapped_ram_window(p)) return 0;
    if (!n64_is_hw_mmio(p)) return *(int8_t*)(rdram + ((p & 0x007FFFFFu) ^ 3u));
    uint32_t w = n64_mmio_read32(p & ~3u);
    uint32_t shift = (3u - (p & 3u)) * 8u;
    return (int8_t)((w >> shift) & 0xFFu);
}

static inline void n64_mem_write8(uint8_t* rdram, uint64_t vaddr, uint8_t val) {
    uint32_t p = n64_vaddr_to_paddr((uint32_t)vaddr);
    if (n64_is_unmapped_ram_window(p)) return;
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
