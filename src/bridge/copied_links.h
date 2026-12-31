#ifndef S32_COPIED_LINKS_H
#define S32_COPIED_LINKS_H

#include <CoreServices/CoreServices.h>

struct s32_link; /* a link that is being copied or moved */
struct s32_link *s32_link_new(const char *from, const char *folder, CFStringRef name, int move); /* NULL if it is no link */
void s32_link_free(struct s32_link *l);
const char *s32_link_made(struct s32_link *l, OSStatus error); /* makes the link that macOS failed to make, NULL if it need not or can't */
CFDictionaryRef s32_link_status(CFDictionaryRef status);       /* of an operation that is done after all */

/* folder, or what stands for it when the item can't be made there */
const char *s32_copy_folder(const char *from, const char *folder, CFStringRef name, char *out, size_t size);
OSStatus s32_copy_or_move(const char *from, const char *folder, CFStringRef name, char **target, OptionBits options, int move);

#endif
