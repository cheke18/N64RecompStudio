// Arranque de una ROM en un interprete MIPS: el propio juego descomprime (o descifra) su codigo en la RDRAM y el
// analizador lo recoge de ahi. Solo emula lo que el arranque necesita: CPU (con FPU, TLB e interrupciones) y lo
// minimo de PI, SI, VI, AI, SP, DP y MI; las tareas del RSP "terminan" sin ejecutarse.
#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

class TaskProgress;

struct BootSnapshot
{
    std::vector<uint8_t> ram;        // RDRAM (8 MiB, big endian) al terminar
    std::vector<uint32_t> executed;  // direcciones fisicas de RDRAM ejecutadas, en orden creciente
    uint64_t instructions = 0;
};

// `rom` en orden big endian (.z64). `loadAddress` es donde IPL3 copia 1 MiB desde 0x1000 y donde empieza a ejecutar.
// Termina al llegar a `maxInstructions` o cuando deja de ejecutar codigo nuevo durante `stallLimit` instrucciones
BootSnapshot runBootEmulation(const uint8_t* rom, size_t size, uint32_t loadAddress, int cic,
                              uint64_t maxInstructions = 900000000ull, uint64_t stallLimit = 200000000ull,
                              TaskProgress* task = nullptr);  // avance sobre maxInstructions y cancelacion
