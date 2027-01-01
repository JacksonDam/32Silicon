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

/* The drive of a mounted disc image: whether the service is one, and the device and the size of the disc in it. */
int iokit_drive(uint32_t service, char *device, size_t room, uint64_t *bytes);
int iokit_disc_kind(io_service_t media); /* 0: no disc, 1: CD, 2: DVD */

/* The tables of functions that a program gets from IOCreatePlugInInterfaceForService */
struct plugin_entry {
    bridge_fn fn;
    const char *name;
};
uint32_t plugin_interface(uint32_t *table, const struct plugin_entry *entries, unsigned count);
#define INTERFACE(entries)                                                                                                       \
    ({                                                                                                                           \
        static uint32_t table_;                                                                                                  \
        plugin_interface(&table_, entries, sizeof(entries) / sizeof(entries[0]));                                                \
    })
int optical_drive_plug_in(struct gcall *c); /* IOCreatePlugInInterfaceForService, if it is about a drive */
int optical_drive_let_go(uint32_t guest); /* IODestroyPlugInInterface */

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
