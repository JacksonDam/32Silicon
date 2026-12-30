#ifndef S32_FONT_FILES_H
#define S32_FONT_FILES_H

#include <CoreFoundation/CoreFoundation.h>

CFDataRef s32_old_cmap(CFDataRef cmap);      /* the table with the formats of the time added, NULL if it has one of them */
void s32_font_file(char *path, size_t size); /* a font's path becomes that of a copy with such a table if it needs one */
void s32_real_font(char *path, size_t size); /* and back, for calls that take a font's file */

#endif
