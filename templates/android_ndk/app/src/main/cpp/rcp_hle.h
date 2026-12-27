#ifndef RCP_HLE_H
#define RCP_HLE_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

void rcp_hle_init(void);
void rcp_hle_write_dmem(uint32_t offset, uint32_t val);
uint32_t rcp_hle_read_dmem(uint32_t offset);
void rcp_hle_submit_task(const uint8_t* rdram, size_t rdramSize);
// Lista de comandos del RDP enviada por la CPU (DPC_START/DPC_END): direccion fisica y bytes
void rcp_hle_submit_rdp_list(const uint8_t* rdram, uint32_t physAddr, uint32_t bytes);
// Tarea grafica con un microcodigo que no se traduce a alto nivel: 1 si hay que emularla (rsp_lle) y pasar aqui sus ordenes
int rcp_hle_needs_rsp(const uint8_t* rdram);
// Ordenes que el microcodigo emulado mando al RDP (palabras de 32 bits), triangulos con sus coeficientes incluidos
void rcp_hle_submit_rdp_stream(const uint8_t* rdram, const uint32_t* words, size_t count);
void rcp_hle_render_gl(int viewportW, int viewportH);
uint32_t rcp_hle_get_draw_calls(void);
uint32_t rcp_hle_color_image(void);  // framebuffer en el que dibujo la ultima tarea grafica
bool rcp_hle_task_full_sync(void);  // la ultima tarea grafica acabo con G_RDPFULLSYNC: solo entonces el RDP avisa (interrupcion DP)
// El VI pasa a mostrar `origin` (direccion fisica): entrega el cuadro armado sobre un fondo de la RDRAM
void rcp_hle_vi_origin(const uint8_t* rdram, uint32_t origin);
// El contexto EGL se va a destruir (llamar desde el hilo de render): los objetos GL se volveran a crear
void rcp_hle_gl_lost(void);
// Memoria baja: la siguiente tarea grafica reduce la cache de texturas
void rcp_hle_trim_textures(void);
// Ancho de linea del VI: distingue las imagenes que se muestran de las que el juego usa como memoria
void rcp_hle_set_vi_width(uint32_t width);
void rcp_hle_set_vi_columns(uint32_t columns, uint32_t xScale);
void rcp_hle_set_vi_rows(uint32_t rows, uint32_t yScale);
// 1 = el VI muestra 640 puntos de ancho pero solo ~240 lineas del framebuffer (CyberTiger)
void rcp_hle_set_vi_half_height(int half);
// 0 = imagen 4:3 centrada; 1 = estirada a toda la pantalla
void rcp_hle_set_stretch(int stretch);
void rcp_hle_set_quality(int scale, int msaa, int shaderCache, const char* cacheDir);
// Espera hasta `timeoutMs` a un cuadro distinto de `lastSeq`; devuelve el numero del ultimo entregado
uint32_t rcp_hle_wait_frame(uint32_t lastSeq, uint32_t timeoutMs);

// Contadores desde la llamada anterior: tareas graficas interpretadas, cuadros dibujados por GL y sus tiempos
typedef struct { uint32_t tasks, renders, glDraws; uint64_t submitNs, renderNs, uploadNs; } RcpPerf;
void rcp_hle_take_perf(RcpPerf* out);

#ifdef __cplusplus
}
#endif

#endif
