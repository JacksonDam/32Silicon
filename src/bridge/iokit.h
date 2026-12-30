#ifndef S32_IOKIT_H
#define S32_IOKIT_H

#include "bridge.h"

#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/IOKitLib.h>
#include <IOKit/hid/IOHIDLib.h>

struct iokit_target {
    uint32_t function;
    uint32_t context;
    struct iokit_target *next;
    void (*host)(struct iokit_target *target, int kind, CFIndex length); /* instead of the function */
};

struct iokit_target *iokit_target(uint32_t function, uint32_t context);
int iokit_refuses_devices(void);
uint32_t iokit_display_service(uint32_t display);
uint32_t iokit_alias(uint64_t host, uint64_t size, uint32_t want, int fixed, int prot, uint32_t *start, uint32_t *span);
void iokit_alias_release(uint32_t start, uint32_t span);
void iokit_connect_closed(uint32_t connect);
CFDataRef iokit_serialize(CFTypeRef value);

/* Entries of the I/O Registry that the runtime makes. */
struct pad;
int iokit_made(uint32_t name);
uint32_t iokit_add_device(struct pad *pad, CFDictionaryRef identity);
void iokit_device_came(uint32_t service);
void iokit_device_gone(uint32_t service);
int iokit_device_is_gone(uint32_t service);
struct pad *iokit_device_pad(uint32_t service);
uint32_t iokit_made_interest(uint32_t service, IONotificationPortRef port, struct iokit_target *target, uint32_t *notification);
void iokit_post(mach_port_t port);

void bridge_iokit_registry_register(void);
void bridge_iohid_register(void);
void bridge_iohid_plugin_register(void);
void bridge_forcefeedback_register(void);
void bridge_iokit_more_register(void);
void bridge_iokit_extra_register(void);
void bridge_iokit_mig_register(void);
void bridge_iohidsystem_register(void);
void bridge_iosurface_register(void);

#endif
