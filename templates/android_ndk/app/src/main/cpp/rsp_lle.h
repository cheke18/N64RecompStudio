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

// Instrucciones del RSP ejecutadas desde la ultima llamada
uint64_t rsp_lle_take_count();
