#ifndef S32_CF_H
#define S32_CF_H

#include "bridge.h"
#include "handles.h"

#include <CoreFoundation/CoreFoundation.h>

enum {
    CF_GUEST_ALLOCATOR_USE_CONTEXT = 1,
};

#define CF_COPY_BYTES 0x100u
#define CF_COPY_UNICHARS 0x101u
#define CF_COPY_ENCODINGS 0x102u
#define CF_COPY_COMPONENTS 0x103u
#define CF_COPY_PASCAL 0x40000000u
#define CF_COPY_CSTRING 0x80000000u

CFAllocatorRef cf_guest_allocator(void);
CFURLRef cf_path_url(CFURLRef url);
CFURLRef cf_url_with_host(CFURLRef url);
CFStringRef cf_plain_spaces(CFStringRef text, UniChar to);
CFURLRef cf_url_without_parameters(CFURLRef url, CFStringRef *parameters);
CFURLRef cf_url_change_path(CFURLRef url, CFURLRef (^change)(CFURLRef));
CFArrayRef cf_path_urls(CFArrayRef urls);
CFStringRef cf_zone_abbreviation(CFTimeZoneRef tz, CFAbsoluteTime at);
CFAllocatorRef cf_allocator_in(uint32_t guest);
CFAllocatorRef cf_deallocator_in(uint32_t guest);
uint32_t cf_allocator_out(CFAllocatorRef host);
uint32_t cf_system_allocator_guest(void);

uint32_t cf_constant_string_bytes(uint32_t guest, int *unicode, uint32_t *length);
uint32_t cf_constant_for_host(const void *host);
CFArrayRef cf_array_of_objects(CFArrayRef array);
CFPropertyListRef cf_plist_of_objects(CFPropertyListRef plist);
CFArrayRef cf_array_of_words(const uint32_t *words, CFIndex count);
CFArrayRef cf_array_of_raw_values(CFArrayRef array);
CFArrayRef cf_copy_number_keys(CFDictionaryRef d); /* in order, NULL for a dictionary with other keys */
int cf_is_tagged(const void *host);
const void *cf_settle(const void *object);
uint32_t cf_give(const void *object);
void cf_make_immortal(const void *host);
int cf_is_immortal(const void *host);
CFStringRef cf_lasting_string(CFStringRef text);

uint32_t cf_guest_copy(const void *object, uint32_t kind, const void *bytes, uint32_t size);
void cf_free_with_object(const void *object, uint32_t guest_pointer, CFAllocatorRef deallocator);
void cf_note_dying(const void *object);

uint32_t cf_retain_stub(void);
uint32_t cf_release_stub(void);
uint32_t cf_copy_string_stub(void);
uint32_t cf_stub_address(const char *name);

CFStringRef cf_format(CFStringRef format, uint32_t args, const void *locale);
/* as Foundation does it: every object describes itself */
CFStringRef cf_format_objects(CFStringRef format, uint32_t args, const void *locale);
void cf_append_format(CFMutableStringRef out, CFStringRef format, uint32_t args, const void *locale);

CFBundleRef cf_main_bundle(void);
void cf_bundle_created(CFBundleRef bundle);
void cf_bundle_releasing(const void *object);
struct gimage *cf_bundle_image(CFBundleRef bundle);
struct gimage *cf_bundle_load(CFBundleRef bundle);
void cf_bundle_unload(CFBundleRef bundle);
CFBundleRef cf_bundle_with_identifier(CFStringRef identifier);
void cf_bundle_open_frameworks(void (*open)(const char *path));
int cf_bundle_resource_file(CFBundleRef b, int localized, char *path, size_t size);
int16_t s32_bundle_resources_open(CFBundleRef bundle, int16_t *localized);
CFURLRef cf_copy_system_file_url(CFURLRef url);
CFURLRef cf_copy_new_file_url(CFURLRef url);
CFStringRef cf_copy_file_system_path(CFURLRef url, CFURLPathStyle style);
CFStringRef cf_shown_path(CFStringRef path);
CFURLRef cf_path_url_for(CFURLRef asked, CFURLRef made);
CFStringRef cf_current_application(void);

CFPropertyListRef s32_prefs_copy_app_value(CFStringRef key, CFStringRef application);
void s32_prefs_set_app_value(CFStringRef key, CFPropertyListRef value, CFStringRef application);
Boolean s32_prefs_app_synchronize(CFStringRef application);
CFPropertyListRef s32_prefs_copy_value(CFStringRef key, CFStringRef application, CFStringRef user, CFStringRef host);
void s32_prefs_set_value(CFStringRef key, CFPropertyListRef value, CFStringRef application, CFStringRef user,
                         CFStringRef host);
Boolean s32_prefs_synchronize(CFStringRef application, CFStringRef user, CFStringRef host);
CFArrayRef s32_prefs_copy_key_list(CFStringRef application, CFStringRef user, CFStringRef host);
CFDictionaryRef s32_prefs_copy_search_list(CFStringRef application);
CFArrayRef s32_prefs_copy_applications(void);
void s32_prefs_add_suite(CFStringRef application, CFStringRef suite);
void s32_prefs_remove_suite(CFStringRef application, CFStringRef suite);

CFStringRef s32_guest_object_description(uint32_t value);
CFStringRef s32_guest_object_formatted(uint32_t value, const void *locale);
const void *s32_guest_object_host(uint32_t value);

void bridge_cf_register(void);
void cf_core_register(void);
void cf_string_register(void);
void cf_collections_register(void);
void cf_types_register(void);
void cf_url_register(void);
void cf_bundle_register(void);
void cf_prefs_register(void);
void cf_runloop_register(void);
void cf_stream_register(void);

static inline const void *CFA(const struct gcall *c, unsigned i)
{
    return s32_cf_from_guest(c->args[i]);
}

static inline void RCF(struct gcall *c, const void *object)
{
    c->eax = s32_cf_to_guest(object);
}

static inline void RGIVE(struct gcall *c, const void *object)
{
    c->eax = cf_give(object);
}

static inline void RBOOL(struct gcall *c, int value)
{
    c->eax = value ? 1 : 0;
}

static inline CFRange ARANGE(const struct gcall *c, unsigned i)
{
    return CFRangeMake((int32_t)c->args[i], (int32_t)c->args[i + 1]);
}

CFRange cf_checked_range(struct gcall *c, unsigned i, CFIndex length);

static inline void RRANGE(struct gcall *c, CFRange r)
{
    c->eax = (uint32_t)(int32_t)r.location;
    c->edx = (uint32_t)(int32_t)r.length;
}

static inline void gw_range(uint32_t address, CFRange r)
{
    if (!address) return;
    gw32(address, (uint32_t)(int32_t)r.location);
    gw32(address + 4, (uint32_t)(int32_t)r.length);
}

static inline uint32_t cf_clamp_index(CFIndex value)
{
    if (value > INT32_MAX) return INT32_MAX;
    if (value < INT32_MIN) return (uint32_t)INT32_MIN;
    return (uint32_t)(int32_t)value;
}

#endif
