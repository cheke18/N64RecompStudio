// Interprete MIPS III de respaldo: ejecuta el codigo que el juego carga en memoria mientras corre (overlays
// descomprimidos en el monton, rutinas copiadas) y para el que no hay funcion recompilada. Trabaja sobre el mismo
// recomp_context y la misma RDRAM que el codigo recompilado: llama a las funciones nativas cuando existen y estas
// vuelven a entrar en el interprete por LOOKUP_FUNC.
//
// `syscall` se emula como en la consola: se ejecuta el vector de excepciones del propio juego (0x80000180) hasta su
// `eret` y se sigue donde el manejador diga. Banjo-Tooie carga asi sus overlays.
#pragma once

#include <stddef.h>
#include <stdint.h>

#include "recomp.h"

#ifdef __cplusplus
extern "C" {
#endif

// Ejecuta el codigo invitado en `vram` hasta que retorna (o hasta un `syscall` que acaba retornando)
void n64_interp_call(uint8_t* rdram, recomp_context* ctx, uint32_t vram);

// Posicion del interprete en el hilo actual (para que los estados guardados distingan donde esta parado)
size_t n64_interp_frames(uint64_t* out, size_t max);

// Instrucciones interpretadas desde la ultima llamada
uint64_t n64_interp_take_count(void);

#ifdef __cplusplus
}
#endif
