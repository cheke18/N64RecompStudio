// Arranque de la consola segun el codigo IPL3 de la ROM (bytes 0x40..0xFFF). Lo comparten el runtime y la
// herramienta de escritorio (RomAnalyzer / AndroidExporter) para cargar el juego en la misma direccion.
#pragma once

#include <cstddef>
#include <cstdint>

namespace n64boot {

inline uint32_t crc32(const uint8_t* data, size_t size) {
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < size; ++i) {
        crc ^= data[i];
        for (int bit = 0; bit < 8; ++bit) crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
    }
    return ~crc;
}

// Chip CIC de la ROM (en orden big endian) segun la huella de su IPL3; 0 = desconocido (p. ej. homebrew)
inline int detectCic(const uint8_t* rom, size_t size) {
    if (!rom || size < 0x1000) return 0;
    switch (crc32(rom + 0x40, 0x1000 - 0x40)) {
        case 0x6170A4A1u: return 6101;
        case 0x90BB6CB5u: return 6102;
        case 0x0B050EE0u: return 6103;
        case 0x98BC2C86u: return 6105;
        case 0xACC8580Au: return 6106;
        case 0x009E9EA3u: return 7102;
        default: return 0;
    }
}

// El IPL3 de 6103 y 6106 resta 1 y 2 MiB al punto de entrada de la cabecera
inline uint32_t entryShift(int cic) { return cic == 6103 ? 0x100000u : cic == 6106 ? 0x200000u : 0u; }

// Direccion donde IPL3 copia 1 MiB desde ROM 0x1000 y donde empieza a ejecutar
inline uint32_t loadAddress(uint32_t headerEntry, int cic) {
    const uint32_t address = headerEntry - entryShift(cic);
    return (address >= 0x80000400u && address < 0x80800000u) ? address : 0x80000400u;
}

}  // namespace n64boot
