#ifndef S32_KEYBOARD_LAYOUTS_H
#define S32_KEYBOARD_LAYOUTS_H

#include <stdint.h>

/* The guest 'KCHR' data and the identifier of the current keyboard layout. */
uint32_t keyboard_current_kchr(void);
int32_t keyboard_current_identifier(void);

/* The character that a key types in the current layout with each of these Carbon modifiers, 0 for none. */
int keyboard_layout_characters(uint32_t code, const uint32_t *modifiers, int count, uint16_t *characters);

#endif
