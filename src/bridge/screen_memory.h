#ifndef S32_SCREEN_MEMORY_H
#define S32_SCREEN_MEMORY_H

#include <stdint.h>

uint32_t s32_screen_memory(void); /* 0 unless the display is the program's */
void s32_screen_memory_hold(int on);
void carbon_screen_memory_changed(void);

void s32_display_port_present(const uint8_t *pixels, int width, int height, int32_t row_bytes, int depth);
void s32_display_port_hide(void);

#endif
