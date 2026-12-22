// Emulador del RSP (unidad escalar y vectorial) para los microcodigos que no se traducen a alto nivel: los
// decodificadores de video propios, los motores de audio como el de Factor 5 (Resident Evil 2) o las tareas JPEG.
// La tarea se ejecuta como en la consola: rspboot en IMEM, cabecera en DMEM 0xFC0, hasta la instruccion `break`.
// Los graficos conocidos (F3D*, S2DEX) y las listas de audio de libultra siguen en rcp_hle / audio_hle.
#pragma once

#include <stdint.h>
#include <vector>

// `dmem`: copia de los 4 KB de memoria de datos en orden big endian; entra con lo que escribio la CPU y sale con el
// resultado. `rdram`: memoria del juego con las palabras invertidas. Devuelve false si el microcodigo no termina
// `rdp`: si no es nulo, recibe las ordenes que el microcodigo manda al RDP (DPC_START / DPC_END), en orden y ya copiadas
bool rsp_lle_run_task(uint8_t* rdram, uint8_t* dmem, std::vector<uint32_t>* rdp = nullptr);

// Tarea grafica que puede quedar a medias: el microcodigo espera a que la CPU le de una senal por SP_STATUS (World
// Driver Championship recibe la lista por trozos). `dmem` y `rdp` deben seguir vivos hasta que termine. El llamante
// garantiza que solo un hilo usa estas funciones a la vez
enum class RspResult { Idle, Finished, Waiting, Failed };
RspResult rsp_lle_run_graphics(uint8_t* rdram, uint8_t* dmem, std::vector<uint32_t>* rdp);
// Escritura de la CPU en SP_STATUS: anota las senales y, si la tarea grafica esperaba, la continua
RspResult rsp_lle_signal_graphics(uint32_t value, std::vector<uint32_t>* rdp, bool resume = true);
bool rsp_lle_graphics_waiting();
uint32_t rsp_lle_graphics_status();
// Interrupciones SP que la tarea grafica ha pedido sin terminar (cada trozo de World Driver acaba asi)
unsigned rsp_lle_graphics_take_interrupts();

// Instrucciones del RSP ejecutadas desde la ultima llamada
uint64_t rsp_lle_take_count();
