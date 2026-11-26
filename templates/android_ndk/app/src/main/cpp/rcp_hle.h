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
void rcp_hle_render_gl(int viewportW, int viewportH);
uint32_t rcp_hle_get_draw_calls(void);

#ifdef __cplusplus
}
#endif

#endif
