// Estados guardados de un juego recompilado.
//
// La CPU del juego corre como codigo nativo en un hilo por OSThread, asi que un estado solo es coherente cuando
// todos esos hilos estan parados en `osRecvMesg`: su continuacion son sus registros (recomp_context), la RDRAM y
// su pila nativa. Esta ultima no se puede copiar; por eso al cargar se exige que cada hilo este detenido en la
// misma cola y por la misma cadena de llamadas que al guardar. Con el reloj de video detenido los juegos
// vuelven siempre a sus esperas de VBlank, que es donde se cumple.
//
// `waitEnter`, `waitLeave`, `quiescent`, `save` y `load` se llaman con el mutex de las colas de mensajes tomado.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "recomp.h"

namespace savestate {

// Bloque de memoria que forma parte del estado; `tag` (hasta 7 caracteres) lo identifica en el archivo
struct Region { const char* tag; void* data; size_t size; };

enum class Result { Ok, Retry, Fail };  // Retry: algun hilo esta en otro punto; avanzar un VBlank y repetir

// Alta y baja del hilo actual. `key` identifica el OSThread entre ejecuciones (direccion de su estructura)
void threadBegin(uint32_t key, recomp_context* ctx);
void threadEnd();

// El hilo actual esta bloqueado esperando un mensaje; con el juego en pausa anota ademas su cadena de llamadas
void waitEnter(uint32_t queue, uint32_t msgOut, bool paused);
void waitLeave();

// Todos los hilos del juego estan detenidos en una espera sin mensajes
bool quiescent(uint8_t* rdram);

// El hilo actual tiene por encima (OSThread.priority) algun hilo del juego que ahora mismo esta ejecutando
bool outranked(uint8_t* rdram);

Result save(const std::string& path, const char gameId[4], const std::vector<Region>& regions, std::string& error);
Result load(const std::string& path, const char gameId[4], const std::vector<Region>& regions, std::string& error);

}  // namespace savestate
