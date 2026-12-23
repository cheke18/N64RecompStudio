#ifndef AUDIO_HLE_H
#define AUDIO_HLE_H

#include <stdint.h>

// HLE de las tareas de audio del RSP (ABI estandar de libultra, "ABI1": la de Super Mario 64) y salida PCM
// estereo por AAudio. Las direcciones son de RDRAM, con los bytes en el orden que usa el runtime (^3).

// Ejecuta la lista de comandos de una tarea M_AUDTASK (data_ptr / data_size de la OSTask)
void audio_hle_run_task(uint8_t* rdram, uint32_t dataPtr, uint32_t dataSize);
// true si el juego necesita su microcodigo de audio emulado (voces MP3); la respuesta no cambia una vez afirmativa
bool audio_hle_needs_rsp(const uint8_t* rdram, uint32_t dataPtr, uint32_t dataSize);

// Interfaz de audio (AI): frecuencia de muestreo, envio de un bufer y bytes que quedan por reproducir
void audio_out_set_rate(uint32_t hz);
void audio_out_push(const uint8_t* rdram, uint32_t paddr, uint32_t bytes);
uint32_t audio_out_pending_bytes(void);
void audio_out_set_paused(bool paused);
void audio_out_set_volume(int percent);  // 0..100
// Libera el dispositivo de audio (app detenida o actividad destruida); se reabre al reanudar
void audio_out_close(void);

// Contadores desde la llamada anterior
struct AudioPerf {
    uint32_t tasks, commands, unknownCommands;
    uint64_t framesIn, framesOut, silentFrames, droppedFrames;
    uint32_t peak, rate, deviceRate;  // pico de amplitud de lo recibido (0..32767)
    uint64_t clipped;                 // muestras recibidas a fondo de escala (saturadas en la mezcla)
};
void audio_hle_take_perf(AudioPerf* out);

#endif
