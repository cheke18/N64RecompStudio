// setjmp / longjmp del juego (los procesos de Hudson: Bomberman, Mario Party). Cada pila del juego vive en una fibra
// del PC: longjmp cambia de fibra y, ya en ella, deshace hasta el punto donde se hizo setjmp. El exportador reconoce
// las dos rutinas por su codigo; anade N64_SETJMP_POINT tras cada llamada a setjmp y n64_longjmp al entrar en longjmp.
#ifndef N64_CORO_H
#define N64_CORO_H

#include <setjmp.h>
#include "recomp.h"

typedef struct n64_esc_mark { jmp_buf jb; uint32_t sp; struct n64_esc_mark* prev; } n64_esc_mark;

#ifdef __cplusplus
extern "C" {
#endif

// Tras la rutina del juego (que ya guardo sus registros): marca el punto de vuelta. NULL = sin soporte
jmp_buf* n64_setjmp_mark(uint8_t* rdram, recomp_context* ctx, uint32_t raOffset);
// Al entrar en longjmp. 1 = hecho aqui (no seguir); 0 = ejecutar la rutina del juego
int n64_longjmp(uint8_t* rdram, recomp_context* ctx, recomp_func_t* self, uint32_t raOffset);
void n64_longjmp_tail(uint8_t* rdram, recomp_context* ctx, uint32_t vram);  // longjmp sin traducir (interpretado)
// Corrutina que corre en la misma pila del juego que quien la reanuda (Worms Armageddon): la rutina de arranque hace setjmp y
// llama al cuerpo, que cede con setjmp(propio) + longjmp(al de quien lo reanuda). En la consola el cuerpo sigue entero debajo de
// quien reanuda (le deja un hueco en la pila); aqui ese longjmp deshacia la pila del PC y reanudar saltaba a un marco muerto
// (STATUS_BAD_STACK). Tras el setjmp, `self` se repite desde el principio (`entry`: registros al entrar) en una fibra propia.
// 1 = la rutina ya se ha ejecutado alli entera (salir); con un longjmp a su punto no vuelve: sigue por el setjmp
int n64_coro_branch(uint8_t* rdram, recomp_context* ctx, const recomp_context* entry, recomp_func_t* self, recomp_func_t* longjmpFn);
// Cambio de tarea propio de un juego (guarda todo, cambia $sp y salta a la direccion guardada en la pila nueva):
// al entrar en la rutina, tras `sw $sp`, tras `lw $sp` y en lugar de su salto final
void n64_switch_enter(recomp_context* ctx);
void n64_switch_save(recomp_context* ctx);
void n64_switch_load(recomp_context* ctx);
void n64_switch_leave(uint8_t* rdram, recomp_context* ctx, uint32_t target);
// Salida de proceso al estilo longjmp (el exportador la detecta: una rutina "marca" guarda $ra/$fp/$sp y llama al proceso, y una
// "salida" los restaura y hace `jr $ra`): la marca anota su $sp, la salida, si cambio $sp, vuelve a la marca que lo tenga
void n64_esc_enter(n64_esc_mark* mark, recomp_context* ctx);
void n64_esc_leave(n64_esc_mark* mark);
void n64_esc_after(recomp_context* ctx);
// Cambio de proceso en una sola rutina del juego (guarda el contexto del actual en una estructura, elige el siguiente y salta
// a su longjmp: WWF Attitude, ECW Hardcore Revolution). `entry` es la rutina, `longjmpAddr` / `longjmpFn` su longjmp y
// `raOffset` donde guardan $ra
void n64_task_switch(uint8_t* rdram, recomp_context* ctx, uint32_t entry, uint32_t longjmpAddr, recomp_func_t* longjmpFn, uint32_t raOffset);
// Cambio de proceso en una rutina que guarda el contexto en la estructura de $a1 y restaura el de $a0 (Mortal Kombat Mythologies):
// sustituye a la rutina entera. `entry` es la rutina (para el interprete donde no hay fibras), `longjmpFn` el longjmp del juego
int n64_swap_context(uint8_t* rdram, recomp_context* ctx, uint32_t entry, recomp_func_t* longjmpFn, uint32_t raOffset, uint32_t selfSwap);
// Arranque de un proceso en pila nueva (NBA Hangtime): `$sp = $a0; $a0 = $a2; salta a $a1` en su propia fibra. Quien lo lanza sigue
// cuando algun proceso hace longjmp a su estructura (`longjmpFn` es el longjmp del juego)
void n64_spawn_stack(uint8_t* rdram, recomp_context* ctx, recomp_func_t* longjmpFn);
// Tareas cooperativas de un planificador propio (Rally Challenge 2000): el planificador llama a la tarea con `jalr`; la
// tarea cede saltando al epilogo del planificador y este, mas tarde, llama a la rutina que la reanuda (`resume`). Cada
// tarea corre en su fibra: `run` sustituye al `jalr` y `leave` va al entrar en el epilogo (1 = la tarea se ha reanudado)
void n64_green_run(uint8_t* rdram, recomp_context* ctx, uint32_t target, uint32_t resume);
int n64_green_leave(uint8_t* rdram, recomp_context* ctx);

#ifdef __cplusplus
}
#endif

#define N64_SETJMP_POINT(raOffset) \
    do { jmp_buf* jb_ = n64_setjmp_mark(rdram, ctx, (raOffset)); if (jb_) (void)setjmp(*jb_); } while (0)

#define N64_SETJMP_CORO(raOffset, self, jump) \
    do { jmp_buf* jb_ = n64_setjmp_mark(rdram, ctx, (raOffset)); if (jb_) { if (!setjmp(*jb_)) { if (n64_coro_branch(rdram, ctx, &n64_entry_, self, jump)) return; } } } while (0)

#define N64_ESC_MARK(fn) \
    do { n64_esc_mark m_; n64_esc_enter(&m_, ctx); if (!setjmp(m_.jb)) { fn(rdram, ctx); n64_esc_leave(&m_); } } while (0)
#define N64_ESC_JUMP(fn) \
    do { const uint32_t sp0_ = (uint32_t)ctx->r29; fn(rdram, ctx); if ((uint32_t)ctx->r29 != sp0_) n64_esc_after(ctx); } while (0)

#endif
