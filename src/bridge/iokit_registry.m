#pragma clang diagnostic ignored "-Wdeprecated-declarations"

#include "bridge.h"
#include "cf.h"
#include "disc_drive.h"
#include "handles.h"
#include "hid_pads.h"
#include "iokit.h"
#include "../log.h"

#include <DiskArbitration/DiskArbitration.h>
#import <Foundation/Foundation.h>
#include <IOKit/IOKitLib.h>
#include <IOKit/IOMessage.h>
#include <IOKit/OSMessageNotification.h>
#include <mach/mach.h>
#include <pthread.h>

/* The I/O Registry: the host's, and beside it entries of the runtime's. Those are a display with an older graphics card, the
   input devices of hid_pads.m, which programs look for as they did for a USB mouse: a HID device whose parents are its USB
   interface and the USB device, and optical drives with the mounted images of CDs and DVDs in them. A name of theirs looks like
   a port's but is in a range where the kernel gives out none. */

enum { FIRST_NAME = 0x53320003, NAME_STEP = 4, MOST_OBJECTS = 1 << 20, FOR_ENTRIES = 1 << 10, SEARCH_DEPTH = 64 };
enum kind { NOTHING, ENTRY, ITERATOR, NOTIFICATION };

struct object {
    enum kind kind;
    uint32_t name, refs, serial;
    struct object *next; /* of the entries or the notifications */
    /* an entry */
    struct object *parent;
    NSArray *classes;
    NSString *title, *place;
    NSDictionary *properties;
    struct pad *pad;
    int gone;
    uint64_t media; /* the host's entry of the disc, for a drive and its driver */
    /* an iterator */
    NSMutableArray *names;
    NSUInteger at;
    /* a notification: an iterator with a match, or a service somebody is interested in */
    NSDictionary *match;
    struct iokit_target *target;
    struct object *service;
    int leaving, armed;
    natural_t type;
    mach_port_t port;
    io_iterator_t host;
};

static pthread_mutex_t lock = PTHREAD_RECURSIVE_MUTEX_INITIALIZER;
static struct object **objects;
static uint32_t object_count, object_room, first_free;
static struct object *entries, *last_entry, *notifications;
static struct object *display;

/* NULL when the program has let go of nothing for so long that no name is left. */
static struct object *new_object(enum kind kind)
{
    static uint32_t made;
    uint32_t k = first_free;
    while (k < object_count && objects[k]) ++k;
    if (k >= (kind == ENTRY ? MOST_OBJECTS : MOST_OBJECTS - FOR_ENTRIES)) return NULL;
    if (k == object_room) {
        uint32_t room = object_room ? 2 * object_room : 64;
        struct object **more = realloc(objects, room * sizeof(*objects));
        if (!more) return NULL;
        objects = more;
        object_room = room;
    }
    struct object *o = calloc(1, sizeof(*o));
    if (!o) return NULL;
    if (k == object_count) ++object_count;
    first_free = k + 1;
    objects[k] = o;
    o->kind = kind;
    o->refs = 1;
    o->name = FIRST_NAME + k * NAME_STEP;
    o->serial = ++made;
    if (kind == ENTRY) {
        if (last_entry) last_entry->next = o;
        else entries = o;
        last_entry = o;
    } else if (kind == NOTIFICATION) {
        o->next = notifications;
        notifications = o;
    }
    return o;
}

static struct object *object_named(uint32_t name, enum kind kind)
{
    uint32_t k = (name - FIRST_NAME) / NAME_STEP;
    if (name < FIRST_NAME || (name - FIRST_NAME) % NAME_STEP || k >= object_count || !objects[k]) return NULL;
    return kind == NOTHING || objects[k]->kind == kind ? objects[k] : NULL;
}

static struct object *made(uint32_t name, enum kind kind)
{
    if (name < FIRST_NAME || name >= FIRST_NAME + (uint32_t)MOST_OBJECTS * NAME_STEP) return NULL;
    pthread_mutex_lock(&lock);
    struct object *o = object_named(name, kind);
    pthread_mutex_unlock(&lock);
    return o;
}

int iokit_made(uint32_t name) { return made(name, NOTHING) != NULL; }

static void drop(uint32_t name)
{
    pthread_mutex_lock(&lock);
    struct object *o = object_named(name, NOTHING);
    if (!o) {
        pthread_mutex_unlock(&lock);
        IOObjectRelease(name);
        return;
    }
    if (o->kind == ENTRY || --o->refs) {
        pthread_mutex_unlock(&lock);
        return;
    }
    uint32_t k = (name - FIRST_NAME) / NAME_STEP;
    objects[k] = NULL;
    if (k < first_free) first_free = k;
    struct object **at = &notifications;
    while (o->kind == NOTIFICATION && *at != o) at = &(*at)->next;
    if (o->kind == NOTIFICATION) *at = o->next;
    pthread_mutex_unlock(&lock);
    for (NSNumber *left in o->names) {
        if ([left unsignedIntValue]) drop([left unsignedIntValue]);
    }
    if (o->host) IOObjectRelease(o->host);
    if (o->port) mach_port_deallocate(mach_task_self(), o->port);
    [o->names release];
    [o->match release];
    free(o);
}

/* The entries */

static struct object *new_entry(struct object *parent, NSString *classes, NSString *title, NSString *place, NSDictionary *properties)
{
    struct object *o = new_object(ENTRY);
    if (!o) return NULL;
    o->parent = parent;
    o->classes = [[[classes componentsSeparatedByString:@" "] arrayByAddingObjectsFromArray:@[ @"IOService", @"IORegistryEntry", @"OSObject" ]] retain];
    o->title = [title retain];
    o->place = [place retain];
    o->properties = [properties retain];
    return o;
}

static NSData *word(uint32_t value) { return [NSData dataWithBytes:&value length:4]; }

static void make_display(void)
{
    @autoreleasepool {
        const char model[] = "AMD Radeon HD 6970M";
        pthread_mutex_lock(&lock);
        struct object *card = new_entry(NULL, @"IOPCIDevice", @"GFX0", @"0", @{
            @"class-code" : word(0x030000), @"vendor-id" : word(0x1002), @"device-id" : word(0x6720), @"revision-id" : word(0),
            @"subsystem-id" : word(0x00b6106b), @"subsystem-vendor-id" : word(0x106b), @"model" : [NSData dataWithBytes:model length:sizeof(model)],
            @"VRAM,totalMB" : @1024});
        display = new_entry(card, @"IODisplayConnect", @"display0", @"0",
                            @{@"IOProviderClass" : @"IODisplayConnect", @"IOFBMemorySize" : @(1024 * 1024 * 1024)});
        pthread_mutex_unlock(&lock);
    }
}

uint32_t iokit_display_service(uint32_t id)
{
    static pthread_once_t once = PTHREAD_ONCE_INIT;
    static int wanted = -1;
    (void)id;
    if (wanted < 0) {
        const char *vendor = getenv("S32_GPU_VENDOR");
        wanted = !vendor || strcmp(vendor, "none") != 0;
    }
    if (!wanted) return 0;
    pthread_once(&once, make_display);
    return display ? display->name : 0;
}

uint32_t iokit_add_device(struct pad *pad, CFDictionaryRef of)
{
    @autoreleasepool {
        NSDictionary *d = (NSDictionary *)of;
        NSNumber *vendor = d[@kIOHIDVendorIDKey], *product = d[@kIOHIDProductIDKey], *location = d[@kIOHIDLocationIDKey];
        NSNumber *version = d[@kIOHIDVersionNumberKey] ?: @0;
        NSString *title = d[@kIOHIDProductKey] ?: @"Device", *place = [NSString stringWithFormat:@"%x", [location unsignedIntValue]];
        int usage = [d[@kIOHIDPrimaryUsageKey] intValue], boots = usage == kHIDUsage_GD_Mouse ? 2 : usage == kHIDUsage_GD_Keyboard ? 1 : 0;
        pthread_mutex_lock(&lock);
        struct object *device = new_entry(NULL, @"IOUSBDevice IOUSBNub", title, place, @{
            @"idVendor" : vendor, @"idProduct" : product, @"bcdDevice" : version, @"locationID" : location, @"bNumConfigurations" : @1,
            @"USB Product Name" : title, @"USB Vendor Name" : d[@kIOHIDManufacturerKey] ?: @"", @"Device Speed" : @0, @"USB Address" : @2,
            @"bDeviceClass" : @0, @"bDeviceSubClass" : @0, @"bDeviceProtocol" : @0, @"bMaxPacketSize0" : @8});
        struct object *interface = new_entry(device, @"IOUSBInterface IOUSBNub", @"IOUSBInterface", @"0", @{
            @"idVendor" : vendor, @"idProduct" : product, @"bcdDevice" : version, @"locationID" : location, @"bConfigurationValue" : @1,
            @"bInterfaceNumber" : @0, @"bAlternateSetting" : @0, @"bNumEndpoints" : @1, @"bInterfaceClass" : @3,
            @"bInterfaceSubClass" : @(boots != 0), @"bInterfaceProtocol" : @(boots)});
        struct object *service = new_entry(interface, @"IOUSBHIDDriver IOUSBHIDDevice IOHIDDevice", @"IOUSBHIDDriver", nil, nil);
        if (service) service->pad = pad;
        uint32_t name = service ? service->name : 0;
        pthread_mutex_unlock(&lock);
        return name;
    }
}

struct pad *iokit_device_pad(uint32_t service)
{
    struct object *o = made(service, ENTRY);
    return o ? o->pad : NULL;
}

int iokit_device_is_gone(uint32_t service)
{
    struct object *o = made(service, ENTRY);
    return o && o->gone;
}

/* Drives. The disc itself stays the host's entry, whose class becomes that of a CD or a DVD and whose parents the drive's. */

static NSString *image_path(io_object_t media)
{
    for (NSString *key in @[ @"image-path", @"DiskImageURL" ]) {
        id value = [(id)IORegistryEntrySearchCFProperty(media, kIOServicePlane, (CFStringRef)key, NULL, kIORegistryIterateRecursively | kIORegistryIterateParents) autorelease];
        if ([value isKindOfClass:[NSData class]]) value = [[[NSString alloc] initWithData:value encoding:NSUTF8StringEncoding] autorelease];
        if ([value isKindOfClass:[NSString class]]) return value;
    }
    return nil;
}

static NSNumber *number(io_object_t of, NSString *key)
{
    id value = [(id)IORegistryEntryCreateCFProperty(of, (CFStringRef)key, NULL, 0) autorelease];
    return [value isKindOfClass:[NSNumber class]] ? value : nil;
}

static int device_of(io_service_t media, char *device, size_t room)
{
    id name = [(id)IORegistryEntryCreateCFProperty(media, CFSTR("BSD Name"), NULL, 0) autorelease];
    return [name isKindOfClass:[NSString class]] && snprintf(device, room, "/dev/r%s", [name UTF8String]) < (int)room;
}

/* Any image in a format for discs, and one in Apple's format for all disks if it holds a whole disc */
static int is_disc(io_service_t media)
{
    char device[64];
    NSString *format = [[image_path(media) pathExtension] lowercaseString];
    if (!format || ![number(media, @"Whole") boolValue]) return 0;
    return [@[ @"cdr", @"iso", @"toast" ] containsObject:format] || ([format isEqual:@"dmg"] && device_of(media, device, sizeof(device)) && disc_is_whole(device));
}

int iokit_disc_kind(io_service_t media)
{
    static struct {
        uint64_t id;
        int kind;
    } known[64];
    static unsigned next;
    uint64_t id = 0;
    if (!media || made(media, NOTHING) || !IOObjectConformsTo(media, "IOMedia") || IORegistryEntryGetRegistryEntryID(media, &id) != KERN_SUCCESS) return 0;
    pthread_mutex_lock(&lock);
    unsigned k = 0;
    while (k < 64 && known[k].id != id) ++k;
    if (k == 64) @autoreleasepool {
        k = next++ % 64;
        known[k].id = id;
        known[k].kind = !is_disc(media) ? 0 : disc_is_dvd([number(media, @"Size") unsignedLongLongValue]) ? 2 : 1;
    }
    int kind = known[k].kind;
    pthread_mutex_unlock(&lock);
    return kind;
}

/* The driver of the drive that the disc is in, whose parent is the drive, or NULL for what is no disc. */
static struct object *driver_of(io_object_t media)
{
    uint64_t id = 0;
    if (!media || made(media, NOTHING) || IORegistryEntryGetRegistryEntryID(media, &id) != KERN_SUCCESS) return NULL;
    pthread_mutex_lock(&lock);
    struct object *o = entries;
    while (o && (o->media != id || !o->parent)) o = o->next;
    if (!o && iokit_disc_kind(media)) {
        struct object *drive = new_entry(NULL, @"IODVDServices IODVDBlockStorageDevice IOCDBlockStorageDevice IOBlockStorageDevice", @"IODVDServices", nil, @{
            @"IOClass" : @"IODVDServices", @"IOProviderClass" : @"IOSCSIPeripheralDeviceType05", @"device-type" : @"DVD",
            @"SCSITaskDeviceCategory" : @"SCSITaskAuthoringDevice",
            @"Device Characteristics" : @{@"Vendor Name" : @"32Silicn", @"Product Name" : @"Disc Image DVD", @"Product Revision Level" : @"1.0"},
            @"Protocol Characteristics" : @{@"Physical Interconnect" : @"ATAPI", @"Physical Interconnect Location" : @"Internal"}});
        o = !drive ? NULL : new_entry(drive, @"IODVDBlockStorageDriver IOCDBlockStorageDriver IOBlockStorageDriver IOStorage", @"IODVDBlockStorageDriver", nil,
                                      @{@"IOClass" : @"IODVDBlockStorageDriver", @"IOProviderClass" : @"IODVDBlockStorageDevice"});
        if (drive) drive->media = id;
        if (o) o->media = id;
    }
    pthread_mutex_unlock(&lock);
    return o;
}

/* The next entry towards the root: a name to release. */
static io_registry_entry_t above(io_registry_entry_t entry)
{
    io_registry_entry_t parent = 0;
    struct object *o = made(entry, ENTRY), *driver = o ? NULL : driver_of(entry);
    if (driver) return driver->name;
    if (o && o->parent) return o->parent->name;
    if (o) return IOServiceGetMatchingService(kIOMasterPortDefault, IOServiceMatching("IOPlatformExpertDevice"));
    return IORegistryEntryGetParentEntry(entry, kIOServicePlane, &parent) == KERN_SUCCESS ? parent : 0;
}

/* Whether one of the entries above is a drive's driver */
static int is_on_disc(io_registry_entry_t entry)
{
    int found = 0;
    if (!entry || made(entry, NOTHING)) return 0;
    IOObjectRetain(entry);
    for (int depth = 0; entry && !found && depth < SEARCH_DEPTH; ++depth) {
        io_registry_entry_t next = above(entry);
        found = made(next, ENTRY) != NULL;
        IOObjectRelease(entry);
        entry = next;
    }
    if (entry && !made(entry, NOTHING)) IOObjectRelease(entry);
    return found;
}

static const char *class_of_disc(io_object_t host)
{
    int kind = host ? iokit_disc_kind(host) : 0;
    return !kind ? NULL : kind == 2 ? "IODVDMedia" : "IOCDMedia";
}

static io_service_t media_of(struct object *o)
{
    return o->media ? IOServiceGetMatchingService(kIOMasterPortDefault, IORegistryEntryIDMatching(o->media)) : 0;
}

int iokit_drive(uint32_t service, char *device, size_t room, uint64_t *bytes)
{
    struct object *o = made(service, ENTRY);
    io_service_t media = o ? media_of(o) : 0;
    if (!media) return 0;
    @autoreleasepool {
        int named = device_of(media, device, room);
        *bytes = [number(media, @"Size") unsignedLongLongValue];
        IOObjectRelease(media);
        return named && *bytes;
    }
}

static NSDictionary *properties_of(struct object *o)
{
    if (o->properties || !o->pad) return o->properties;
    NSDictionary *found = (NSDictionary *)pad_copy_registry_properties(o->pad);
    NSMutableDictionary *all = [found mutableCopy];
    all[@"IOClass"] = o->classes[0];
    all[@"IOProviderClass"] = @"IOUSBInterface";
    [found release];
    pthread_mutex_lock(&lock);
    if (o->properties) [all release];
    else o->properties = all;
    pthread_mutex_unlock(&lock);
    return o->properties;
}

static CFTypeRef copy_property(struct object *o, CFStringRef key, int parents)
{
    for (; o; o = parents ? o->parent : NULL) {
        CFTypeRef value = (CFTypeRef)properties_of(o)[(NSString *)key];
        if (value) return CFRetain(value);
    }
    return NULL;
}

/* Matching */

static int is_about_hid(NSDictionary *match)
{
    NSString *class = [match isKindOfClass:[NSDictionary class]] ? match[@kIOProviderClassKey] : nil;
    return [class isKindOfClass:[NSString class]] && [@[ @"IOHIDDevice", @"IOUSBHIDDevice", @"IOUSBHIDDriver" ] containsObject:class];
}

static int has_properties(NSDictionary *match, NSDictionary *(^properties)(void))
{
    id wanted = match[@kIOPropertyMatchKey];
    if ([wanted isKindOfClass:[NSDictionary class]]) wanted = @[ wanted ];
    if (![wanted isKindOfClass:[NSArray class]]) return 1;
    NSDictionary *has = properties();
    for (NSDictionary *one in wanted) {
        int all = 1;
        for (NSString *key in one) all &= [has[key] isEqual:one[key]];
        if (all) return 1;
    }
    return 0;
}

static int entry_matches(struct object *o, NSDictionary *match)
{
    if (!o->pad || o->gone || ![o->classes containsObject:match[@kIOProviderClassKey]]) return 0;
    if (match[@"IONameMatch"] || match[@"IOParentMatch"] || match[@"IOLocationMatch"] || match[@"IOPathMatch"]) return 0;
    if (!pad_matches(o->pad, (CFDictionaryRef)match)) return 0;
    return has_properties(match, ^{ return properties_of(o); });
}

/* A search for discs or for drives that write them, which a class or the category of a device names */
static int is_about_discs(NSDictionary *match)
{
    if (![match isKindOfClass:[NSDictionary class]]) return 0;
    id properties = match[@kIOPropertyMatchKey];
    if ([properties isKindOfClass:[NSDictionary class]] && properties[@"SCSITaskDeviceCategory"]) return 1;
    NSArray *classes = @[ @"IOCDMedia", @"IODVDMedia", @"IODVDServices", @"IODVDBlockStorageDevice", @"IOCDBlockStorageDevice",
                          @"IODVDBlockStorageDriver", @"IOCDBlockStorageDriver" ];
    return [classes containsObject:match[@kIOProviderClassKey] ?: @""];
}

/* Adds the disc, its driver and its drive, or the one the search is for. */
static int add_disc(NSMutableArray *names, io_service_t media, NSDictionary *match)
{
    const char *class = class_of_disc(media);
    NSString *wanted = match[@kIOProviderClassKey] ?: @"IODVDServices";
    int more = 0;
    for (struct object *o = class ? driver_of(media) : NULL; o; o = o->parent) {
        if (![o->classes containsObject:wanted] || !has_properties(match, ^{ return o->properties; })) continue;
        [names addObject:@(o->name)];
        ++more;
    }
    if (class && [wanted isEqual:@(class)] && has_properties(match, ^{
            CFMutableDictionaryRef all = NULL;
            IORegistryEntryCreateCFProperties(media, &all, NULL, 0);
            return [(NSDictionary *)all autorelease];
        })) {
        IOObjectRetain(media);
        [names addObject:@(media)];
        ++more;
    }
    return more;
}

static int take_discs(NSMutableArray *names, io_iterator_t media, NSDictionary *match)
{
    int more = 0;
    for (io_object_t s; (s = IOIteratorNext(media)); IOObjectRelease(s)) more += add_disc(names, s, match);
    return more;
}

static void find_discs(mach_port_t port, NSDictionary *match, NSMutableArray *names)
{
    io_iterator_t media = 0;
    IOServiceGetMatchingServices(port, IOServiceMatching("IOMedia"), &media);
    if (media) take_discs(names, media, match);
    if (media) IOObjectRelease(media);
}

/* Takes what is left of a host iterator and leaves out what macOS keeps for programs with a permission. */
static int take_from(NSMutableArray *names, io_iterator_t host)
{
    int more = 0;
    for (io_object_t s; (s = IOIteratorNext(host));) {
        if (pads_hide_service(s)) {
            IOObjectRelease(s);
            continue;
        }
        [names addObject:@(s)];
        ++more;
    }
    return more;
}

static void add_matching(NSMutableArray *names, NSDictionary *match)
{
    for (struct object *o = entries; o; o = o->next) {
        if (entry_matches(o, match)) [names addObject:@(o->name)];
    }
}

static void drop_all(NSArray *names)
{
    for (NSNumber *name in names) drop([name unsignedIntValue]);
}

static kern_return_t new_iterator(NSMutableArray *names, uint32_t *iterator)
{
    pthread_mutex_lock(&lock);
    struct object *o = new_object(ITERATOR);
    if (o) o->names = [names retain];
    *iterator = o ? o->name : 0;
    pthread_mutex_unlock(&lock);
    if (!o) drop_all(names);
    return o ? KERN_SUCCESS : kIOReturnNoResources;
}

static CFDictionaryRef consumed(uint32_t guest)
{
    CFDictionaryRef dictionary = guest ? s32_cf_from_guest(guest) : NULL;
    if (dictionary) CFRetain(dictionary);
    return dictionary;
}

/* Consumes the dictionary, which is about HID or discs. */
static kern_return_t find_devices(mach_port_t port, CFDictionaryRef match, NSMutableArray *names)
{
    if (is_about_discs((NSDictionary *)match)) find_discs(port, (NSDictionary *)match, names);
    else pads_start();
    pthread_mutex_lock(&lock);
    add_matching(names, (NSDictionary *)match);
    pthread_mutex_unlock(&lock);
    io_iterator_t host = 0;
    kern_return_t r = IOServiceGetMatchingServices(port, match, &host);
    if (host) {
        take_from(names, host);
        IOObjectRelease(host);
    }
    return [names count] ? KERN_SUCCESS : r;
}

static uint32_t next_of(uint32_t iterator)
{
    pthread_mutex_lock(&lock);
    struct object *o = object_named(iterator, NOTHING);
    if (!o) {
        pthread_mutex_unlock(&lock);
        return IOIteratorNext(iterator);
    }
    uint32_t next = o->at < [o->names count] ? [o->names[o->at] unsignedIntValue] : 0;
    if (next) ++o->at;
    else o->armed = 1;
    pthread_mutex_unlock(&lock);
    if (next && !iokit_made(next)) IOObjectRetain(next);
    return next;
}

BRIDGE(b_IOServiceGetMatchingServices)
{
    CFDictionaryRef match = consumed(A(c, 1));
    uint32_t iterator = 0;
    kern_return_t r;
    if (!is_about_hid((NSDictionary *)match) && !is_about_discs((NSDictionary *)match)) {
        r = IOServiceGetMatchingServices(A(c, 0), match, &iterator);
    } else @autoreleasepool {
        NSMutableArray *names = [NSMutableArray array];
        r = find_devices(A(c, 0), match, names);
        if (r == KERN_SUCCESS) r = new_iterator(names, &iterator);
    }
    if (A(c, 2)) gw32(A(c, 2), iterator);
    R32(c, (uint32_t)r);
}

BRIDGE(b_IOServiceGetMatchingService)
{
    CFDictionaryRef match = consumed(A(c, 1));
    if (!is_about_hid((NSDictionary *)match) && !is_about_discs((NSDictionary *)match)) {
        R32(c, IOServiceGetMatchingService(A(c, 0), match));
        return;
    }
    @autoreleasepool {
        NSMutableArray *names = [NSMutableArray array];
        find_devices(A(c, 0), match, names);
        uint32_t first = [[names firstObject] unsignedIntValue];
        if (first) [names removeObjectAtIndex:0];
        drop_all(names);
        R32(c, first);
    }
}

BRIDGE(b_IOIteratorNext) { R32(c, next_of(A(c, 0))); }

BRIDGE(b_IOIteratorReset)
{
    struct object *o = made(A(c, 0), NOTHING);
    if (o) o->at = 0;
    else IOIteratorReset(A(c, 0));
}

BRIDGE(b_IOIteratorIsValid) { R32(c, made(A(c, 0), NOTHING) ? 1 : (uint32_t)IOIteratorIsValid(A(c, 0))); }

/* Notifications of the runtime's devices are messages to the program's notification port, as the kernel sends them. So they come where
   the program listens to the port, wait while it doesn't, and end with the port. */

static void *serial_of(const struct object *o) { return (void *)(uintptr_t)((uint64_t)o->serial << 32 | o->name); }

static struct object *notification_of(void *serial)
{
    struct object *o = object_named((uint32_t)(uintptr_t)serial, NOTIFICATION);
    return o && serial_of(o) == serial ? o : NULL;
}

static struct iokit_target *target_of(void *serial)
{
    pthread_mutex_lock(&lock);
    struct object *o = notification_of(serial);
    struct iokit_target *t = o ? o->target : NULL;
    pthread_mutex_unlock(&lock);
    return t;
}

static void call_matched(void *serial, io_iterator_t none)
{
    (void)none;
    struct iokit_target *t = target_of(serial);
    if (!t) return;
    const uint32_t args[2] = {t->context, (uint32_t)(uintptr_t)serial};
    cpu_call(t->function, args, 2);
}

static void call_interest(void *serial, io_service_t service, natural_t message, void *argument)
{
    struct iokit_target *t = target_of(serial);
    if (!t) return;
    const uint32_t args[4] = {t->context, service, message, (uint32_t)(uintptr_t)argument};
    cpu_call(t->function, args, 4);
}

/* The port with a right to send to it, so that its name is given to no other port when the program destroys it. */
static mach_port_t port_to_tell(IONotificationPortRef from)
{
    mach_port_t port = IONotificationPortGetMachPort(from);
    mach_port_limits_t limits = {MACH_PORT_QLIMIT_LARGE};
    mach_port_set_attributes(mach_task_self(), port, MACH_PORT_LIMITS_INFO, (mach_port_info_t)&limits, MACH_PORT_LIMITS_INFO_COUNT);
    return mach_port_insert_right(mach_task_self(), port, port, MACH_MSG_TYPE_MAKE_SEND) == KERN_SUCCESS ? port : MACH_PORT_NULL;
}

static int post(const struct object *o, uint32_t service, natural_t message)
{
    struct {
        mach_msg_header_t header;
        _Alignas(8) uint8_t content[sizeof(struct OSNotificationHeader64) + sizeof(struct IOServiceInterestContent64)];
    } m = {.header = {.msgh_bits = MACH_MSGH_BITS(MACH_MSG_TYPE_COPY_SEND, 0), .msgh_remote_port = o->port, .msgh_id = kOSNotificationMessageID}};
    struct OSNotificationHeader64 *about = (void *)m.content;
    struct IOServiceInterestContent64 *interest = (void *)about->content;
    m.header.msgh_size = sizeof(m.header) + sizeof(*about);
    about->type = o->type;
    about->reference[kIOMatchingCalloutRefconIndex] = (uintptr_t)serial_of(o);
    if (o->type == kIOServiceMessageNotificationType) {
        m.header.msgh_size += sizeof(*interest);
        about->size = sizeof(*interest);
        about->reference[kIOInterestCalloutFuncIndex] = (uintptr_t)call_interest;
        about->reference[kIOInterestCalloutServiceIndex] = service;
        interest->messageType = message;
    } else {
        about->reference[kIOMatchingCalloutFuncIndex] = (uintptr_t)call_matched;
    }
    return mach_msg(&m.header, MACH_SEND_MSG | MACH_SEND_TIMEOUT, m.header.msgh_size, 0, MACH_PORT_NULL, 0, MACH_PORT_NULL) == KERN_SUCCESS;
}

static void host_matched(void *serial, io_iterator_t iterator)
{
    NSMutableArray *names = [NSMutableArray array];
    int tells = 0;
    pthread_mutex_lock(&lock);
    struct object *o = notification_of(serial);
    int more = o && is_about_discs(o->match) ? take_discs(names, iterator, o->match) : take_from(names, iterator);
    if (o) {
        [o->names addObjectsFromArray:names];
        tells = more && o->armed;
        if (tells) o->armed = 0;
    }
    pthread_mutex_unlock(&lock);
    if (!o) drop_all(names);
    if (tells) call_matched(serial, 0);
}

static void matched(void *refcon, io_iterator_t iterator)
{
    const struct iokit_target *t = refcon;
    const uint32_t args[2] = {t->context, iterator};
    cpu_call(t->function, args, 2);
}

static void tell(struct object *service, int leaving)
{
    pthread_mutex_lock(&lock);
    for (struct object *o = notifications; o; o = o->next) {
        if (o->service == service && leaving) {
            post(o, service->name, kIOMessageServiceIsTerminated);
        } else if (o->match && o->leaving == leaving && entry_matches(service, o->match)) {
            [o->names addObject:@(service->name)];
            if (o->armed && post(o, 0, 0)) o->armed = 0;
        }
    }
    pthread_mutex_unlock(&lock);
}

void iokit_device_came(uint32_t name)
{
    @autoreleasepool {
        struct object *o = made(name, ENTRY);
        if (o) tell(o, 0);
    }
}

void iokit_device_gone(uint32_t name)
{
    @autoreleasepool {
        struct object *o = made(name, ENTRY);
        if (!o || o->gone) return;
        tell(o, 1);
        o->gone = 1;
    }
}

uint32_t iokit_made_interest(uint32_t service, IONotificationPortRef port, struct iokit_target *target, uint32_t *notification)
{
    struct object *of = made(service, ENTRY);
    if (!of) return (uint32_t)kIOReturnBadArgument;
    pthread_mutex_lock(&lock);
    struct object *o = new_object(NOTIFICATION);
    if (o) {
        o->service = of;
        o->target = target;
        o->type = kIOServiceMessageNotificationType;
        o->port = port_to_tell(port);
        *notification = o->name;
    }
    pthread_mutex_unlock(&lock);
    return o ? KERN_SUCCESS : (uint32_t)kIOReturnNoResources;
}

static kern_return_t notify_of_devices(IONotificationPortRef port, const char *type, CFDictionaryRef match, struct iokit_target *t, uint32_t *notification)
{
    int discs = is_about_discs((NSDictionary *)match);
    if (!discs) pads_start();
    pthread_mutex_lock(&lock);
    struct object *o = new_object(NOTIFICATION);
    if (!o) {
        pthread_mutex_unlock(&lock);
        CFRelease(match);
        return kIOReturnNoResources;
    }
    o->names = [[NSMutableArray alloc] init];
    o->match = [(NSDictionary *)match copy];
    o->target = t;
    o->leaving = !strcmp(type, kIOTerminatedNotification);
    o->type = o->leaving ? kIOServiceTerminatedNotificationType : strstr(type, "Publish") ? kIOServicePublishNotificationType : kIOServiceMatchedNotificationType;
    o->port = port_to_tell(port);
    uint32_t name = o->name;
    void *serial = serial_of(o);
    if (!o->leaving && !discs) add_matching(o->names, o->match);
    pthread_mutex_unlock(&lock);
    if (discs) {
        CFRelease(match);
        match = IOServiceMatching("IOMedia");
    }
    io_iterator_t host = 0;
    kern_return_t r = IOServiceAddMatchingNotification(port, type, match, host_matched, serial, &host);
    if (r != KERN_SUCCESS) {
        drop(name);
        return r;
    }
    NSMutableArray *names = [NSMutableArray array];
    if (discs) take_discs(names, host, o->match);
    else take_from(names, host);
    pthread_mutex_lock(&lock);
    o->host = host;
    [o->names addObjectsFromArray:names];
    pthread_mutex_unlock(&lock);
    *notification = name;
    return KERN_SUCCESS;
}

BRIDGE(b_IOServiceAddMatchingNotification)
{
    IONotificationPortRef port = A(c, 0) ? handle_host(A(c, 0)) : NULL;
    struct iokit_target *t = iokit_target(A(c, 3), A(c, 4));
    CFDictionaryRef match = consumed(A(c, 2));
    if (!port || !A(c, 1) || !match) {
        if (match) CFRelease(match);
        R32(c, (uint32_t)kIOReturnBadArgument);
        return;
    }
    if (!is_about_hid((NSDictionary *)match) && !is_about_discs((NSDictionary *)match)) {
        io_iterator_t iterator = 0;
        kern_return_t r = IOServiceAddMatchingNotification(port, AS(c, 1), match, t ? matched : NULL, t, &iterator);
        if (A(c, 5)) gw32(A(c, 5), iterator);
        R32(c, (uint32_t)r);
        return;
    }
    @autoreleasepool {
        uint32_t name = 0;
        kern_return_t r = notify_of_devices(port, AS(c, 1), match, t, &name);
        if (A(c, 5)) gw32(A(c, 5), name);
        R32(c, (uint32_t)r);
    }
}

/* Objects and entries */

BRIDGE(b_IOObjectRelease)
{
    if (made(A(c, 0), NOTHING)) {
        drop(A(c, 0));
        R32(c, KERN_SUCCESS);
        return;
    }
    R32(c, (uint32_t)IOObjectRelease(A(c, 0)));
}

BRIDGE(b_IOObjectRetain)
{
    struct object *o = made(A(c, 0), NOTHING);
    if (o) __atomic_add_fetch(&o->refs, 1, __ATOMIC_RELAXED);
    R32(c, o ? KERN_SUCCESS : (uint32_t)IOObjectRetain(A(c, 0)));
}

BRIDGE(b_IOObjectGetRetainCount)
{
    struct object *o = made(A(c, 0), NOTHING);
    R32(c, o ? o->refs : IOObjectGetRetainCount(A(c, 0)));
}

BRIDGE(b_IOObjectGetUserRetainCount)
{
    struct object *o = made(A(c, 0), NOTHING);
    R32(c, o ? o->refs : IOObjectGetUserRetainCount(A(c, 0)));
}

BRIDGE(b_IOObjectIsEqualTo)
{
    int ours = made(A(c, 0), NOTHING) || made(A(c, 1), NOTHING);
    R32(c, ours ? A(c, 0) == A(c, 1) : (uint32_t)IOObjectIsEqualTo(A(c, 0), A(c, 1)));
}

static NSString *class_of(struct object *o)
{
    return o->kind == ENTRY ? o->classes[0] : o->names ? @"IOUserIterator" : @"IOServiceMessageUserNotification";
}

BRIDGE(b_IOObjectConformsTo)
{
    struct object *o = made(A(c, 0), NOTHING);
    if (o) R32(c, A(c, 1) && (o->kind == ENTRY ? [o->classes containsObject:@(AS(c, 1))] : [class_of(o) isEqual:@(AS(c, 1))]));
    else if (A(c, 1) && IOObjectConformsTo(A(c, 0), AS(c, 1))) R32(c, 1);
    else if (!A(c, 1) || (strcmp(AS(c, 1), "IODVDMedia") && strcmp(AS(c, 1), "IOCDMedia"))) R32(c, 0);
    else @autoreleasepool {
        const char *class = class_of_disc(A(c, 0));
        R32(c, class && !strcmp(AS(c, 1), class));
    }
}

static void put_name(struct gcall *c, unsigned to, kern_return_t result, const char *name)
{
    if (A(c, to)) strlcpy(g2h(A(c, to)), name, sizeof(io_name_t));
    R32(c, (uint32_t)result);
}

BRIDGE(b_IOObjectGetClass)
{
    struct object *o = made(A(c, 0), NOTHING);
    io_name_t name = "";
    kern_return_t r = o ? KERN_SUCCESS : IOObjectGetClass(A(c, 0), name);
    @autoreleasepool {
        const char *disc = o || strcmp(name, "IOMedia") ? NULL : class_of_disc(A(c, 0));
        put_name(c, 1, r, o ? [class_of(o) UTF8String] : disc ?: name);
    }
}

BRIDGE(b_IOObjectCopyClass)
{
    struct object *o = made(A(c, 0), NOTHING);
    @autoreleasepool {
        const char *disc = o ? NULL : class_of_disc(A(c, 0));
        R32(c, cf_give(o ? CFRetain((CFStringRef)class_of(o)) : disc ? CFRetain((CFStringRef)@(disc)) : IOObjectCopyClass(A(c, 0))));
    }
}

BRIDGE(b_IORegistryEntryGetName)
{
    struct object *o = made(A(c, 0), ENTRY);
    io_name_t name = "";
    kern_return_t r = o ? KERN_SUCCESS : IORegistryEntryGetName(A(c, 0), name);
    put_name(c, 1, r, o ? [o->title UTF8String] : name);
}

BRIDGE(b_IORegistryEntryGetNameInPlane)
{
    struct object *o = made(A(c, 0), ENTRY);
    io_name_t name = "";
    kern_return_t r = o ? KERN_SUCCESS : IORegistryEntryGetNameInPlane(A(c, 0), AS(c, 1), name);
    put_name(c, 2, r, o ? [o->title UTF8String] : name);
}

BRIDGE(b_IORegistryEntryGetLocationInPlane)
{
    struct object *o = made(A(c, 0), ENTRY);
    io_name_t name = "";
    kern_return_t r = !o ? IORegistryEntryGetLocationInPlane(A(c, 0), AS(c, 1), name) : o->place ? KERN_SUCCESS : kIOReturnNotFound;
    put_name(c, 2, r, o && o->place ? [o->place UTF8String] : name);
}

static int in_plane(struct gcall *c) { return !A(c, 1) || !strcmp(AS(c, 1), kIOServicePlane); }

static NSString *path_of(struct object *o)
{
    NSString *above = o->parent ? path_of(o->parent) : @"IOService:/IOResources/AppleUSBEHCI";
    return [above stringByAppendingFormat:o->place ? @"/%@@%@" : @"/%@", o->title, o->place];
}

BRIDGE(b_IORegistryEntryGetPath)
{
    struct object *o = made(A(c, 0), ENTRY);
    io_string_t path = "";
    kern_return_t r = o ? (in_plane(c) ? KERN_SUCCESS : kIOReturnBadArgument) : IORegistryEntryGetPath(A(c, 0), AS(c, 1), path);
    if (o && in_plane(c)) strlcpy(path, [path_of(o) UTF8String], sizeof(path));
    if (A(c, 2)) memcpy(AP(c, 2), path, sizeof(path));
    R32(c, (uint32_t)r);
}

BRIDGE(b_IORegistryEntryCopyPath)
{
    struct object *o = made(A(c, 0), ENTRY);
    R32(c, cf_give(o ? (in_plane(c) ? CFRetain((CFStringRef)path_of(o)) : NULL) : IORegistryEntryCopyPath(A(c, 0), AS(c, 1))));
}

BRIDGE(b_IORegistryEntryGetRegistryEntryID)
{
    struct object *o = made(A(c, 0), ENTRY);
    uint64_t id = o ? UINT64_C(0x100000000) + o->name : 0;
    kern_return_t r = o ? KERN_SUCCESS : IORegistryEntryGetRegistryEntryID(A(c, 0), &id);
    if (A(c, 1)) gw64(A(c, 1), id);
    R32(c, (uint32_t)r);
}

static CFStringRef key_arg(struct gcall *c, unsigned i) { return A(c, i) ? s32_cf_from_guest(A(c, i)) : NULL; }

/* The one property that a disc has beside those of other media */
static CFStringRef type_of_disc(io_object_t host)
{
    int kind = iokit_disc_kind(host);
    return !kind ? NULL : kind == 2 ? CFSTR("DVD-ROM") : CFSTR("CD-ROM");
}

static CFTypeRef copy_host_property(io_registry_entry_t host, CFStringRef key, IOOptionBits options)
{
    CFTypeRef value = IORegistryEntryCreateCFProperty(host, key, kCFAllocatorDefault, options);
    if (value || !CFEqual(key, CFSTR("Type"))) return value;
    return (value = type_of_disc(host)) ? CFRetain(value) : NULL;
}

BRIDGE(b_IORegistryEntryCreateCFProperty)
{
    struct object *o = made(A(c, 0), ENTRY);
    CFStringRef key = key_arg(c, 1);
    @autoreleasepool {
        R32(c, !key ? 0 : cf_give(o ? copy_property(o, key, 0) : copy_host_property(A(c, 0), key, A(c, 3))));
    }
}

BRIDGE(b_IORegistryEntryCreateCFProperties)
{
    struct object *o = made(A(c, 0), ENTRY);
    CFMutableDictionaryRef properties = NULL;
    kern_return_t r = o ? KERN_SUCCESS : IORegistryEntryCreateCFProperties(A(c, 0), &properties, kCFAllocatorDefault, A(c, 3));
    if (o) properties = CFDictionaryCreateMutableCopy(NULL, 0, (CFDictionaryRef)properties_of(o));
    else if (r == KERN_SUCCESS) @autoreleasepool {
        CFStringRef type = type_of_disc(A(c, 0));
        if (type) CFDictionarySetValue(properties, CFSTR("Type"), type);
    }
    if (A(c, 1)) gw32(A(c, 1), r == KERN_SUCCESS ? cf_give(properties) : 0);
    R32(c, (uint32_t)r);
}

BRIDGE(b_IORegistryEntryGetProperty)
{
    struct object *o = made(A(c, 0), ENTRY);
    if (!o) {
        R32(c, (uint32_t)IORegistryEntryGetProperty(A(c, 0), AS(c, 1), AP(c, 2), AP(c, 3)));
        return;
    }
    id value = A(c, 1) ? properties_of(o)[@(AS(c, 1))] : nil;
    uint32_t number = [value isKindOfClass:[NSNumber class]] ? [value unsignedIntValue] : 0;
    NSData *bytes = [value isKindOfClass:[NSData class]] ? value : [value isKindOfClass:[NSNumber class]] ? [NSData dataWithBytes:&number length:4] :
                    [value isKindOfClass:[NSString class]] ? [NSData dataWithBytes:[value UTF8String] length:strlen([value UTF8String]) + 1] : nil;
    uint32_t room = A(c, 3) ? gr32(A(c, 3)) : 0;
    if (!bytes || !A(c, 2) || !A(c, 3)) {
        R32(c, (uint32_t)kIOReturnNotFound);
        return;
    }
    gw32(A(c, 3), (uint32_t)[bytes length]);
    if ([bytes length] <= room) memcpy(AP(c, 2), [bytes bytes], [bytes length]);
    R32(c, (uint32_t)([bytes length] <= room ? kIOReturnSuccess : kIOReturnOverrun));
}

BRIDGE(b_IORegistryEntrySearchCFProperty)
{
    struct object *o = made(A(c, 0), ENTRY);
    CFStringRef key = key_arg(c, 2);
    int parents = (A(c, 4) & kIORegistryIterateParents) != 0;
    @autoreleasepool {
        CFTypeRef found = NULL;
        if (key && !o && parents && in_plane(c) && is_on_disc(A(c, 0))) {
            io_registry_entry_t at = A(c, 0);
            IOObjectRetain(at);
            while (at && !made(at, ENTRY) && !(found = copy_host_property(at, key, 0))) {
                io_registry_entry_t next = above(at);
                IOObjectRelease(at);
                at = next;
            }
            if (made(at, ENTRY)) found = copy_property(made(at, ENTRY), key, 1);
            else if (at) IOObjectRelease(at);
        } else if (key) {
            found = o ? copy_property(o, key, parents) : IORegistryEntrySearchCFProperty(A(c, 0), AS(c, 1), key, kCFAllocatorDefault, A(c, 4));
        }
        R32(c, cf_give(found));
    }
}

static io_registry_entry_t platform(void) { return IOServiceGetMatchingService(kIOMasterPortDefault, IOServiceMatching("IOPlatformExpertDevice")); }

static NSMutableArray *relatives(struct object *o, int parents, int all)
{
    NSMutableArray *names = [NSMutableArray array];
    for (struct object *below = parents ? NULL : entries; below; below = below->next) {
        if (below->parent != o) continue;
        [names addObject:@(below->name)];
        if (all) [names addObjectsFromArray:relatives(below, 0, 1)];
    }
    io_service_t media = !parents && o && o->media && o->parent ? media_of(o) : 0;
    if (media) [names addObject:@(media)];
    for (int depth = 0; parents && o && depth < SEARCH_DEPTH && (all || !depth); ++depth, o = o->parent)
        [names addObject:@(o->parent ? o->parent->name : platform())];
    return names;
}

/* The parents of an entry of the host's: those up to the disc it is on, and then the drive's */
static NSMutableArray *relatives_on_disc(io_registry_entry_t host, int all)
{
    NSMutableArray *names = [NSMutableArray array];
    while (host) {
        host = above(host);
        struct object *o = made(host, ENTRY);
        if (host) [names addObject:@(host)];
        if (o && all) [names addObjectsFromArray:relatives(o, 1, 1)];
        if (o || !all) break;
    }
    return names;
}

static void one_relative(struct gcall *c, int parents)
{
    struct object *o = made(A(c, 0), ENTRY), *driver = NULL;
    io_registry_entry_t found = 0;
    kern_return_t r;
    if (!o && parents && in_plane(c)) @autoreleasepool {
        driver = driver_of(A(c, 0));
    }
    if (driver) {
        found = driver->name;
        r = KERN_SUCCESS;
    } else if (o) {
        pthread_mutex_lock(&lock);
        NSArray *names = in_plane(c) ? relatives(o, parents, 0) : nil;
        pthread_mutex_unlock(&lock);
        found = [[names firstObject] unsignedIntValue];
        r = found ? KERN_SUCCESS : in_plane(c) ? kIOReturnNoDevice : kIOReturnBadArgument;
    } else {
        r = parents ? IORegistryEntryGetParentEntry(A(c, 0), AS(c, 1), &found) : IORegistryEntryGetChildEntry(A(c, 0), AS(c, 1), &found);
    }
    if (A(c, 2)) gw32(A(c, 2), found);
    R32(c, (uint32_t)r);
}

BRIDGE(b_IORegistryEntryGetParentEntry) { one_relative(c, 1); }
BRIDGE(b_IORegistryEntryGetChildEntry) { one_relative(c, 0); }

static void iterate(struct gcall *c, unsigned out, int parents, int all)
{
    struct object *o = made(A(c, 0), ENTRY);
    uint32_t name = 0;
    kern_return_t r = kIOReturnBadArgument;
    @autoreleasepool {
        pthread_mutex_lock(&lock);
        if (in_plane(c)) r = new_iterator(o ? relatives(o, parents, all) : relatives_on_disc(A(c, 0), all), &name);
        pthread_mutex_unlock(&lock);
    }
    if (A(c, out)) gw32(A(c, out), name);
    R32(c, (uint32_t)r);
}

static int has_drive_above(struct gcall *c, int all)
{
    @autoreleasepool {
        return in_plane(c) && (all ? is_on_disc(A(c, 0)) : driver_of(A(c, 0)) != NULL);
    }
}

BRIDGE(b_IORegistryEntryGetParentIterator)
{
    if (made(A(c, 0), ENTRY) || has_drive_above(c, 0)) iterate(c, 2, 1, 0);
    else R32(c, (uint32_t)IORegistryEntryGetParentIterator(A(c, 0), AS(c, 1), AP(c, 2)));
}

BRIDGE(b_IORegistryEntryGetChildIterator)
{
    if (made(A(c, 0), ENTRY)) iterate(c, 2, 0, 0);
    else R32(c, (uint32_t)IORegistryEntryGetChildIterator(A(c, 0), AS(c, 1), AP(c, 2)));
}

BRIDGE(b_IORegistryEntryCreateIterator)
{
    int parents = (A(c, 2) & kIORegistryIterateParents) != 0, all = (A(c, 2) & kIORegistryIterateRecursively) != 0;
    if (made(A(c, 0), ENTRY) || (parents && has_drive_above(c, all))) iterate(c, 3, parents, all);
    else R32(c, (uint32_t)IORegistryEntryCreateIterator(A(c, 0), AS(c, 1), A(c, 2), AP(c, 3)));
}

BRIDGE(b_IORegistryEntryInPlane)
{
    R32(c, made(A(c, 0), ENTRY) ? (uint32_t)in_plane(c) : (uint32_t)IORegistryEntryInPlane(A(c, 0), AS(c, 1)));
}

BRIDGE(b_IOServiceGetBusyState)
{
    if (!made(A(c, 0), ENTRY)) {
        R32(c, (uint32_t)IOServiceGetBusyState(A(c, 0), AP(c, 1)));
        return;
    }
    if (A(c, 1)) gw32(A(c, 1), 0);
    R32(c, KERN_SUCCESS);
}

BRIDGE(b_IOServiceWaitQuiet) { R32(c, made(A(c, 0), ENTRY) ? KERN_SUCCESS : (uint32_t)IOServiceWaitQuiet(A(c, 0), AP(c, 1))); }

BRIDGE(b_IOServiceMatchPropertyTable)
{
    struct object *o = made(A(c, 0), ENTRY);
    CFDictionaryRef match = (CFDictionaryRef)key_arg(c, 1);
    boolean_t matches = 0;
    kern_return_t r = o ? KERN_SUCCESS : IOServiceMatchPropertyTable(A(c, 0), match, &matches);
    if (o && o->media) matches = match && [o->classes containsObject:((NSDictionary *)match)[@kIOProviderClassKey] ?: @"IOService"] &&
                                has_properties((NSDictionary *)match, ^{ return o->properties; });
    else if (o) matches = is_about_hid((NSDictionary *)match) && entry_matches(o, (NSDictionary *)match);
    if (A(c, 2)) gw32(A(c, 2), matches);
    R32(c, (uint32_t)r);
}

BRIDGE(b_DADiskCopyDescription)
{
    DADiskRef disk = A(c, 0) ? (DADiskRef)s32_cf_from_guest(A(c, 0)) : NULL;
    CFDictionaryRef about = disk ? DADiskCopyDescription(disk) : NULL;
    io_service_t media = about ? DADiskCopyIOMedia(disk) : 0;
    @autoreleasepool {
        const char *class = class_of_disc(media);
        if (class) {
            NSMutableDictionary *all = [(NSDictionary *)about mutableCopy];
            all[(id)kDADiskDescriptionMediaKindKey] = @(class);
            all[(id)kDADiskDescriptionMediaTypeKey] = (id)type_of_disc(media);
            all[(id)kDADiskDescriptionDeviceProtocolKey] = @"ATAPI";
            CFRelease(about);
            about = (CFDictionaryRef)all;
        }
    }
    if (media) IOObjectRelease(media);
    R32(c, cf_give(about));
}

#define D(name) BFN("_" #name, b_##name)

static const struct bridge_def defs[] = {
    D(IOServiceGetMatchingServices), D(IOServiceGetMatchingService), D(IOServiceAddMatchingNotification), D(IOServiceMatchPropertyTable),
    D(IOServiceGetBusyState), D(IOServiceWaitQuiet), D(IOIteratorNext), D(IOIteratorReset), D(IOIteratorIsValid), D(IOObjectRelease),
    D(IOObjectRetain), D(IOObjectGetRetainCount), D(IOObjectGetUserRetainCount), D(IOObjectIsEqualTo), D(IOObjectConformsTo),
    D(IOObjectGetClass), D(IOObjectCopyClass), D(IORegistryEntryGetName), D(IORegistryEntryGetNameInPlane), D(IORegistryEntryGetLocationInPlane),
    D(IORegistryEntryGetPath), D(IORegistryEntryCopyPath), D(IORegistryEntryGetRegistryEntryID), D(IORegistryEntryCreateCFProperty),
    D(IORegistryEntryCreateCFProperties), D(IORegistryEntryGetProperty), D(IORegistryEntrySearchCFProperty), D(IORegistryEntryGetParentEntry),
    D(IORegistryEntryGetChildEntry), D(IORegistryEntryGetParentIterator), D(IORegistryEntryGetChildIterator), D(IORegistryEntryCreateIterator),
    D(IORegistryEntryInPlane), D(DADiskCopyDescription),
};

void bridge_iokit_registry_register(void) { bridge_register(defs, sizeof(defs) / sizeof(defs[0])); }
