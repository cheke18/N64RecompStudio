// setjmp / longjmp del juego (los procesos de Hudson: Bomberman, Mario Party). Cada pila del juego vive en una fibra
// del PC: longjmp cambia de fibra y, ya en ella, deshace hasta el punto donde se hizo setjmp. El exportador reconoce
// las dos rutinas por su codigo; anade N64_SETJMP_POINT tras cada llamada a setjmp y n64_longjmp al entrar en longjmp.
#ifndef N64_CORO_H
#define N64_CORO_H

#include <setjmp.h>
#include "recomp.h"

#ifdef __cplusplus
extern "C" {
#endif

// Tras la rutina del juego (que ya guardo sus registros): marca el punto de vuelta. NULL = sin soporte
jmp_buf* n64_setjmp_mark(uint8_t* rdram, recomp_context* ctx, uint32_t raOffset);
// Al entrar en longjmp. 1 = hecho aqui (no seguir); 0 = ejecutar la rutina del juego
int n64_longjmp(uint8_t* rdram, recomp_context* ctx, recomp_func_t* self, uint32_t raOffset);

#ifdef __cplusplus
}
#endif

#define N64_SETJMP_POINT(raOffset) \
    do { jmp_buf* jb_ = n64_setjmp_mark(rdram, ctx, (raOffset)); if (jb_) (void)setjmp(*jb_); } while (0)

#endif
