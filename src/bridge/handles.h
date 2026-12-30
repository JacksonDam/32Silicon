#ifndef S32_HANDLES_H
#define S32_HANDLES_H

#include <stdint.h>

enum {
    HANDLE_BASE = 0xf8000000u, /* programs ask for 0xf0000000 themselves */
    HANDLE_SIZE = 0x04000000u,
    HANDLE_STRIDE = 16,
    HANDLE_MAGIC = 0x53333248u,
};

struct guest_proxy {
    uint32_t isa;
    uint32_t magic;
    uint32_t legacy[2];
};

struct handle_class {
    uint32_t type;
    int32_t (*count)(uint32_t handle, int change);
};

void handles_init(void);
uint32_t handle_for(const void *host);
uint32_t handle_for_created(const void *host, int *created);
uint32_t handle_for_opaque(const void *host);
uint32_t handle_existing(const void *host);
void *handle_host(uint32_t handle);
int handle_is(uint32_t guest);
int handle_is_opaque(uint32_t handle);
int handle_object_gone(uint32_t handle);
void handle_set_class(uint32_t handle, const struct handle_class *cls);
const struct handle_class *handle_class_of(uint32_t handle);
void handle_detach(uint32_t handle);
void handle_drop(uint32_t handle);
void handle_set_isa_provider(uint32_t (*provider)(const void *host));
void handle_set_layout_provider(void (*provider)(const void *host, uint32_t handle));
void handle_set_object_hooks(uint32_t (*to_guest)(const void *host), void *(*to_host)(uint32_t guest));
uint32_t handle_count(void);

const void *s32_cf_from_guest(uint32_t value);
uint32_t s32_cf_to_guest(const void *object);

#endif
