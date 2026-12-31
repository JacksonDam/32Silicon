#ifndef S32_OBJC_H
#define S32_OBJC_H

#include "cf.h"
#include "format.h"

#include <CoreFoundation/CoreFoundation.h>
#include <stdint.h>

void s32_app_ensure(void);
void s32_request_activation(void);
int s32_never_active(void);
unsigned long s32_unlocked_presentation(unsigned long options);
const char *s32_guest_bundle_path(void);

uint32_t s32_objc_to_guest(const void *object);
uint32_t s32_objc_host_string_constant(const char *name);
uint32_t s32_recorded_constant(const char *symbol);
const void *s32_objc_from_guest(uint32_t value);
CFStringRef s32_objc_create_string_with_format(uint32_t format, struct gva *va, const void *locale);

CFStringRef s32_prefs_current_application(void);
CFDictionaryRef s32_argument_domain(void);
CFDictionaryRef s32_language_settings(void);

#endif
