#ifndef S32_HID_PADS_H
#define S32_HID_PADS_H

#include "iokit.h"

#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/hid/IOHIDLib.h>
#include <IOKit/hid/IOHIDManager.h>

/* Input devices that the runtime itself presents to the program, beside the host's IOHID objects. */

struct pad_element {
    uint32_t cookie, type, collection, page, usage, report, offset, size, count, unit, flags;
    int32_t logical_min, logical_max, physical_min, physical_max, unit_exponent;
    int parent;
    uint32_t duplicate; /* from 1: which value of the element before it */
    int listed; /* a usage of an array: the arrays here are constant, so it stays 0 */
};

struct pad;
struct pad_client;
enum pad_client_kind { PAD_MANAGER, PAD_DEVICE, PAD_QUEUE };
enum pad_callback { PAD_FOUND, PAD_LOST, PAD_VALUE, PAD_REPORT, PAD_AVAILABLE, PAD_CALLBACKS };

/* The object itself when it is one of the runtime's, else NULL. */
const void *pad_device(const void *object);
const void *pad_element(const void *object);
const void *pad_value(const void *object);
const void *pad_transaction(const void *object);
uint32_t pad_type_id(const void *object);

void pads_start(void);
int pads_replace(IOHIDDeviceRef device);
int pads_hide(IOHIDDeviceRef device);
int pads_hide_service(io_service_t service);
struct pad *pads_in_place_of(io_service_t service);
IOOptionBits pads_open_options(IOHIDDeviceRef device, IOOptionBits options);

struct pad_client *pads_manager(IOHIDManagerRef manager);
extern int pads_managers;
void pads_manager_released(const void *manager);
struct pad_client *pad_device_client(const void *device);
struct pad_client *pad_queue_of(const void *object);

void pads_client_match(struct pad_client *client, CFArrayRef dictionaries);
void pads_client_match_values(struct pad_client *client, CFArrayRef dictionaries);
void pads_client_callback(struct pad_client *client, enum pad_callback kind, struct iokit_target *target);
void pads_client_buffer(struct pad_client *client, uint32_t buffer, CFIndex size);
void pads_client_open(struct pad_client *client, int open);
void pads_client_port(struct pad_client *client, mach_port_t port);
void pads_client_schedule(struct pad_client *client, CFRunLoopRef loop, CFStringRef mode, int on);
CFSetRef pads_copy_devices(struct pad_client *client, CFSetRef host);

struct pad *pads_add(const uint8_t *descriptor, size_t length, CFDictionaryRef identity);
void pads_report(struct pad *pad, const uint8_t *report, CFIndex length);
int pads_listeners(struct pad *pad);
int pad_matches(struct pad *pad, CFDictionaryRef match);
CFDictionaryRef pad_copy_registry_properties(struct pad *pad);
const void *pad_create_device(struct pad *pad);
uint32_t pad_service(const void *device);
int pad_is_open(const void *device);

/* hid_input.m */
void hid_input_start(void);
void hid_input_poll(void);
struct pad *hid_input_in_place_of(io_service_t service);

CFTypeRef pad_property(const void *device, CFStringRef key);
void pad_set_property(const void *device, CFStringRef key, CFTypeRef value);
int pad_conforms(const void *device, uint32_t page, uint32_t usage);
CFArrayRef pad_copy_elements(const void *device, CFDictionaryRef matching);
IOReturn pad_get_report(const void *device, uint32_t type, uint32_t report, uint8_t *bytes, CFIndex *length);
const void *pad_current_value(const void *device, const void *element);
IOReturn pad_set_value(const void *device, const void *element, const void *value);
const void *pad_element_with(const void *device, uint32_t cookie);
CFDictionaryRef pad_element_copy_description(const void *element);

const struct pad_element *pad_element_info(const void *element);
const void *pad_element_device(const void *element);
const void *pad_element_parent(const void *element);
CFArrayRef pad_element_children(const void *element);
CFTypeRef pad_element_property(const void *element, CFStringRef key);
void pad_element_set_property(const void *element, CFStringRef key, CFTypeRef value);

const void *pad_value_create(const void *element, uint64_t time, const uint8_t *bytes, CFIndex length);
const void *pad_value_create_integer(const void *element, uint64_t time, int32_t integer);
const void *pad_value_element(const void *value);
uint64_t pad_value_time(const void *value);
CFDataRef pad_value_bytes(const void *value);
int32_t pad_value_integer(const void *value);
double pad_value_scaled(const void *value, uint32_t scale);

const void *pad_queue_create(const void *device, CFIndex depth);
const void *pad_queue_device(struct pad_client *queue);
CFIndex pad_queue_depth(struct pad_client *queue, CFIndex set);
void pad_queue_element(struct pad_client *queue, const void *element, int add);
int pad_queue_contains(struct pad_client *queue, const void *element);
const void *pad_queue_copy_next(struct pad_client *queue);

const void *pad_transaction_create(const void *device, uint32_t direction);
const void *pad_transaction_device(const void *transaction);
uint32_t pad_transaction_direction(const void *transaction, int64_t set);
void pad_transaction_element(const void *transaction, const void *element, int add);
int pad_transaction_contains(const void *transaction, const void *element);
void pad_transaction_set(const void *transaction, const void *element, const void *value, uint32_t options);
const void *pad_transaction_get(const void *transaction, const void *element, uint32_t options);
void pad_transaction_clear(const void *transaction);
IOReturn pad_transaction_commit(const void *transaction);

int pads_test_press(const char *what, double seconds);
int pads_test_report(uint32_t index, const uint8_t *bytes, CFIndex length);
int pads_test_connect(uint32_t index, int connected);

/* Made by iohid.c: calls the program. */
void pads_call(struct iokit_target *target, enum pad_callback kind, const void *sender, const void *item);
void pads_call_report(struct iokit_target *target, const void *sender, uint32_t report, uint32_t buffer, CFIndex size,
                      const uint8_t *bytes, CFIndex length);

#endif
