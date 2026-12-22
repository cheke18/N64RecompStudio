// Planificador de los hilos del juego, como el de libultra.
//
// Cada OSThread corre en su propio hilo nativo, pero solo ejecuta el que tiene el turno: el de mayor prioridad
// (OSThread + 4) entre los listos. El turno cambia al bloquearse en una cola, al ceder y cuando algo despierta
// a uno mas prioritario; en ese caso el que corre lo entrega en su siguiente entrada a una funcion
// (n64_trace_func). Solo se activa en proyectos exportados con el gancho de osStartThread.
//
// Salvo `active`, `isGuest` y `preemptPoint`, todo se llama con el mutex de las colas de mensajes tomado.
#pragma once

#include <atomic>
#include <cstdint>
#include <mutex>

namespace gsched {

enum class Wait { None, Recv, Send, Sleep, Host };

extern std::atomic<bool> g_preempt;  // hay un hilo mas prioritario esperando el turno

void init(std::mutex* queues, uint8_t* rdram);
bool active();
bool isGuest();         // el hilo nativo actual es un OSThread del planificador
uint32_t currentKey();  // direccion fisica de su OSThread, 0 si no lo es

// Alta (o reanudacion) de un OSThread al llamar a osStartThread. Devuelve true si hay que lanzar su hilo nativo
// `pointer`: la direccion virtual con la que el juego nombra la estructura (la que queda en __osRunningThread)
bool start(uint32_t key, uint32_t pointer = 0);
void adopt(uint32_t key, std::unique_lock<std::mutex>& lk);  // el hilo nativo recien creado espera su primer turno
void exit();                                                  // el hilo actual termina
void retireAll();                                             // el juego carga otro programa: no queda ningun hilo
void stop(std::unique_lock<std::mutex>& lk, uint32_t key);    // osStopThread; si es el actual, vuelve al reanudarlo
// osDestroyThread: no vuelve a correr; si es el hilo actual, la llamada no retorna
void destroy(std::unique_lock<std::mutex>& lk, uint32_t key);

bool holds();  // el hilo actual tiene el turno
// Cede el turno y espera (como mucho 4 ms) a recibirlo cuando la cola `queue` tenga datos (Recv) o hueco (Send)
void waitSlice(std::unique_lock<std::mutex>& lk, Wait kind, uint32_t queue);
// El hilo actual esperaba en una cola que se volvio a crear: no vuelve a correr (hasta crearlo de nuevo)
void orphan(std::unique_lock<std::mutex>& lk);
void signal();                                      // cambiaron las colas o las prioridades
bool waiterAbove(uint32_t queue);                   // uno mas prioritario que el actual espera recibir en `queue`
void checkpoint(std::unique_lock<std::mutex>& lk);  // entrega el turno si hay uno mas prioritario listo
void yield(std::unique_lock<std::mutex>& lk);       // osYieldThread
void sleep(std::unique_lock<std::mutex>& lk, uint32_t ms);  // bucle ocioso
// Trabajo que en la consola hace otro procesador (el RSP): el hilo actual entrega el turno mientras lo ejecuta
// y los demas siguen en paralelo; attach lo recupera. detach devuelve false (y no hace falta attach) si no tiene
// el turno o lo conserva con las interrupciones desactivadas
bool detach(std::unique_lock<std::mutex>& lk);
void attach(std::unique_lock<std::mutex>& lk);
void watchdog();      // quita el turno a quien no lo entrega (bucle sin llamadas) para no bloquear el juego
void preemptPoint();  // toma el mutex
void parkIfRetired(); // un hilo destruido que sigue en un bucle no vuelve a correr (sin el mutex tomado)
bool interruptsEnabled();
void interrupts(bool enabled);  // del hilo actual: desactivadas, conserva el turno

}  // namespace gsched
