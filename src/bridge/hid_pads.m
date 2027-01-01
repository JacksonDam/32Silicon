#pragma clang diagnostic ignored "-Wdeprecated-declarations"

#include "bridge.h"
#include "cf.h"
#include "handles.h"
#include "hid_pads.h"
#include "../log.h"

#import <Foundation/Foundation.h>
#include <IOKit/hid/IOHIDManager.h>
#include <mach/mach_time.h>
#include <math.h>
#include <objc/runtime.h>
#include <pthread.h>

/* The input devices the runtime makes for programs: a mouse, a keyboard (hid_input.m) and game pads.

   The programs that run here know pads by vendor and product, from tables that end around 2014, and a pad that is not in the
   table does nothing in most of them. A pad made later is therefore shown to every program as the wired Xbox 360 controller of
   the 360Controller driver, which was how Macs had an Xbox pad then: same identity, elements and reports. */

enum { VARIABLE = 2, RELATIVE = 4 };
enum { MOST_PADS = 32, MOST_ELEMENTS = 1024, MOST_EVENTS = 1024, MOST_REPORTS = 64, LONGEST_REPORT = 512 };

struct layout {
    struct pad_element *elements;
    int *walk; /* the elements as programs get them: each collection is followed by what is in it */
    int count;
    int numbered;
    uint32_t longest[3];
};

struct pad_state {
    int16_t lx, ly, rx, ry;
    uint8_t lt, rt;
    uint16_t buttons;
};

enum { UP = 1, DOWN = 2, LEFT = 4, RIGHT = 8, START = 0x10, BACK = 0x20, LS = 0x40, RS = 0x80, LB = 0x100, RB = 0x200, GUIDE = 0x400,
       A_BUTTON = 0x1000, B_BUTTON = 0x2000, X_BUTTON = 0x4000, Y_BUTTON = 0x8000 };

enum family { FAMILY_OTHER, FAMILY_XBOX, FAMILY_SONY };

struct pad {
    int gone, translated, wired, vendor, product, used;
    NSDictionary *properties;
    struct layout layout;
    int32_t *values;
    uint64_t *times;
    uint8_t last[LONGEST_REPORT];
    CFIndex last_length;
    enum family family;
    struct layout source;
    struct pad_state state;
    IOHIDDeviceRef host;
    uint8_t host_report[LONGEST_REPORT];
    const struct test_pad *test;
    struct pad_state pressed;
    int input;
    uint32_t service;
};

/* What a program has registered with a manager, with a device or with a queue. As in IOKit, two managers have different devices for
   the same pad, a manager gets values and reports through its devices, and closing it takes them off the run loop too. */
struct pad_client {
    struct pad_client *next;
    enum pad_client_kind kind;
    const void *owner;
    struct pad *pad;
    struct pad_client *of; /* the manager of a device, the device of a queue */
    NSMutableArray *devices;
    CFArrayRef match, match_values;
    int matching, open, first, found, gone, left, lost;
    struct iokit_target *targets[PAD_CALLBACKS];
    NSMutableArray *values, *reports;
    CFRunLoopSourceRef source;
    CFRunLoopRef loop;
    CFStringRef mode;
    int busy;
    uint32_t buffer;
    CFIndex buffer_size, depth;
    uint8_t wanted[MOST_ELEMENTS];
    mach_port_t port;
};

static pthread_mutex_t lock = PTHREAD_RECURSIVE_MUTEX_INITIALIZER;
static struct pad *pads[MOST_PADS];
static int pad_count;
static struct pad_client *clients;
int pads_managers;

static void free_client(struct pad_client *c);

@interface S32PadDevice : NSObject { @public struct pad *pad; uint32_t service; struct pad_client *client; NSMutableDictionary *properties; NSObject **elements, **shown; } @end
@interface S32PadElement : NSObject { @public struct pad_element *element; S32PadDevice *device; NSMutableDictionary *properties; } @end
@interface S32PadValue : NSObject { @public S32PadElement *element; uint64_t time; NSData *bytes; } @end
@interface S32PadQueue : NSObject { @public struct pad_client *client; S32PadDevice *device; } @end
@interface S32PadTransaction : NSObject { @public S32PadDevice *device; uint32_t direction; NSMutableDictionary *values, *defaults; } @end

@implementation S32PadDevice
- (void)dealloc
{
    free_client(client);
    for (int k = 0; k < pad->layout.count; ++k) {
        ((S32PadElement *)elements[k])->device = nil;
        [elements[k] release];
        [shown[k] release];
    }
    free(elements);
    free(shown);
    [properties release];
    [super dealloc];
}
@end

@implementation S32PadElement
- (void)dealloc { [properties release]; [super dealloc]; }
@end

@implementation S32PadValue
- (void)dealloc { [element release]; [bytes release]; [super dealloc]; }
@end

@implementation S32PadQueue
- (void)dealloc
{
    free_client(client);
    [device release];
    [super dealloc];
}
@end

@implementation S32PadTransaction
- (void)dealloc { [device release]; [values release]; [defaults release]; [super dealloc]; }
@end

static id pad_kind(const void *object, Class kind)
{
    return object && !cf_is_tagged(object) && [(id)object isKindOfClass:kind] ? (id)object : nil;
}

const void *pad_device(const void *object) { return pad_kind(object, [S32PadDevice class]); }
const void *pad_element(const void *object) { return pad_kind(object, [S32PadElement class]); }
const void *pad_value(const void *object) { return pad_kind(object, [S32PadValue class]); }
const struct pad_element *pad_element_info(const void *element) { return element ? ((S32PadElement *)element)->element : NULL; }
struct pad_client *pad_device_client(const void *device) { return ((S32PadDevice *)device)->client; }

struct pad_client *pad_queue_of(const void *object)
{
    S32PadQueue *q = pad_kind(object, [S32PadQueue class]);
    return q ? q->client : NULL;
}

uint32_t pad_type_id(const void *object)
{
    if (!__atomic_load_n(&pad_count, __ATOMIC_RELAXED) || !object || cf_is_tagged(object)) return 0;
    Class kind = object_getClass((id)object);
    if (kind == [S32PadDevice class]) return (uint32_t)IOHIDDeviceGetTypeID();
    if (kind == [S32PadElement class]) return (uint32_t)IOHIDElementGetTypeID();
    if (kind == [S32PadValue class]) return (uint32_t)IOHIDValueGetTypeID();
    if (kind == [S32PadQueue class]) return (uint32_t)IOHIDQueueGetTypeID();
    if (kind == [S32PadTransaction class]) return (uint32_t)IOHIDTransactionGetTypeID();
    return 0;
}

/* Report descriptors */

struct globals {
    uint32_t page, report, size, count, unit;
    int32_t logical_min, logical_max, physical_min, physical_max, unit_exponent;
};

enum { INPUT, OUTPUT, FEATURE };

struct usage_range { uint32_t page, first, last; };

struct field {
    struct globals g;
    uint32_t flags, offset;
    int kind, parent, range_count;
    struct usage_range *ranges;
};

static struct pad_element *add_element(struct layout *l, uint32_t type, int parent, uint32_t page, uint32_t usage)
{
    if (l->count == MOST_ELEMENTS) return NULL;
    struct pad_element *e = &l->elements[l->count++];
    e->cookie = (uint32_t)l->count;
    e->type = type;
    e->parent = parent;
    e->page = page;
    e->usage = usage;
    return e;
}

static int is_array(const struct pad_element *e) { return e->type != kIOHIDElementTypeCollection && !(e->flags & VARIABLE); }

static struct pad_element *add_part(struct layout *l, const struct field *f, uint32_t page, uint32_t usage, uint32_t at, uint32_t count, int button)
{
    static const uint32_t types[] = {kIOHIDElementTypeInput_Misc, kIOHIDElementTypeOutput, kIOHIDElementTypeFeature};
    const struct globals *g = &f->g;
    struct pad_element *e = add_element(l, button && f->kind == INPUT ? kIOHIDElementTypeInput_Button : types[f->kind], f->parent, page, usage);
    if (!e) return NULL;
    e->report = g->report;
    e->offset = f->offset + at * g->size;
    e->size = g->size;
    e->count = count;
    e->flags = f->flags;
    e->unit = g->unit;
    e->unit_exponent = g->unit_exponent;
    e->logical_min = g->logical_min;
    e->logical_max = g->logical_max;
    int scaled = g->physical_min < g->physical_max;
    e->physical_min = scaled ? g->physical_min : g->logical_min;
    e->physical_max = scaled ? g->physical_max : g->logical_max;
    return e;
}

static void as_button(struct pad_element *e)
{
    e->size = e->count = 1;
    e->logical_min = e->physical_min = 0;
    e->logical_max = e->physical_max = 1;
}

/* An element that holds several values is followed by one for each of them. */
static void add_whole(struct layout *l, const struct field *f, uint32_t page, uint32_t usage, uint32_t at, uint32_t count, int button)
{
    add_part(l, f, page, usage, at, count, button);
    for (uint32_t k = 0; count > 1 && k < count; ++k) {
        struct pad_element *e = add_part(l, f, page, usage, at + k, 1, button);
        if (e) e->duplicate = k + 1;
    }
}

/* An array names some of its usages in each report. Its elements are the field itself and then one for each usage. */
static void add_field(struct layout *l, const struct field *f, int button)
{
    int array = !(f->flags & VARIABLE);
    uint32_t at = 0;
    if (button != (array || f->g.size == 1)) return;
    if (array && f->range_count) add_whole(l, f, f->ranges[0].page, ~0u, 0, f->g.count, 1);
    for (int k = 0; k < f->range_count; ++k) {
        const struct usage_range *r = &f->ranges[k];
        for (uint32_t usage = r->first; usage <= r->last && (array || at < f->g.count) && l->count < MOST_ELEMENTS; ++usage, ++at) {
            if (!button) {
                add_whole(l, f, r->page, usage, at, k == f->range_count - 1 && r->first == r->last ? f->g.count - at : 1, 0);
                continue;
            }
            struct pad_element *e = add_part(l, f, r->page, usage, array ? 0 : at, 1, 1);
            as_button(e);
            e->listed = array;
        }
    }
}

static int walk_below(struct layout *l, int parent, int at)
{
    for (int k = 0; k < l->count; ++k) {
        if (l->elements[k].parent != parent) continue;
        l->walk[at++] = k;
        if (l->elements[k].type == kIOHIDElementTypeCollection) at = walk_below(l, k, at);
    }
    return at;
}

/* Programs number the buttons and axes of a pad by the order of its elements, and some keep the cookies. Both are those of
   Mac OS X (IOHIDFamily's createElementHierarchy): first all collections, then the buttons and arrays, then everything else. */
static void read_layout(struct layout *l, const uint8_t *bytes, size_t length)
{
    struct globals g = {0}, stack[8];
    struct usage_range *ranges = calloc(length + 1, sizeof(*ranges)), *mine = ranges;
    struct field *fields = calloc(length + 1, sizeof(*fields));
    uint32_t first = 0, offsets[3][256] = {{0}};
    int range_count = 0, field_count = 0, depth = 0, parent = -1;
    free(l->elements);
    free(l->walk);
    memset(l, 0, sizeof(*l));
    l->elements = calloc(MOST_ELEMENTS, sizeof(*l->elements));
    l->walk = calloc(MOST_ELEMENTS, sizeof(*l->walk));
    for (size_t at = 0; at < length;) {
        uint8_t item = bytes[at++];
        size_t size = item & 3;
        if (size == 3) size = 4;
        if (item == 0xfe || at + size > length) break;
        uint32_t u = 0;
        for (size_t k = 0; k < size; ++k) u |= (uint32_t)bytes[at + k] << 8 * k;
        int32_t s = size == 1 ? (int8_t)u : size == 2 ? (int16_t)u : (int32_t)u;
        uint32_t page = size == 4 ? u >> 16 : g.page, usage = u & 0xffff;
        at += size;
        switch (item & 0xfc) {
        case 0x04: g.page = u; break;
        case 0x14: g.logical_min = s; break;
        case 0x24: g.logical_max = g.logical_min >= 0 ? (int32_t)u : s; break;
        case 0x34: g.physical_min = s; break;
        case 0x44: g.physical_max = g.physical_min >= 0 ? (int32_t)u : s; break;
        case 0x54: g.unit_exponent = s; break;
        case 0x64: g.unit = u; break;
        case 0x74: g.size = u; break;
        case 0x84: g.report = u & 0xff; l->numbered = 1; break;
        case 0x94: g.count = u; break;
        case 0xa4: if (depth < 8) stack[depth++] = g; break;
        case 0xb4: if (depth) g = stack[--depth]; break;
        case 0x08: mine[range_count++] = (struct usage_range){page, usage, usage}; break;
        case 0x18: first = usage; break;
        case 0x28: if (usage >= first) mine[range_count++] = (struct usage_range){page, first, usage}; break;
        case 0xa0: {
            struct pad_element *e = add_element(l, kIOHIDElementTypeCollection, parent, range_count ? mine->page : g.page, range_count ? mine->first : 0);
            if (!e) break;
            e->collection = u;
            parent = l->count - 1;
            break;
        }
        case 0xc0: if (parent >= 0) parent = l->elements[parent].parent; break;
        case 0x80:
        case 0x90:
        case 0xb0: {
            int kind = (item & 0xfc) == 0x80 ? INPUT : (item & 0xfc) == 0x90 ? OUTPUT : FEATURE;
            uint32_t *offset = &offsets[kind][g.report];
            if (g.size > 32 || g.count > 8 * LONGEST_REPORT) goto read;
            fields[field_count++] = (struct field){g, u, *offset, kind, parent, range_count, mine};
            *offset += g.size * g.count;
            uint32_t whole = (*offset + 7) / 8 + (g.report != 0);
            if (whole > l->longest[kind]) l->longest[kind] = whole;
            break;
        }
        }
        if (!(item & 0x0c)) {
            mine += range_count;
            range_count = 0;
            first = 0;
        }
    }
read:
    for (int button = 1; button >= 0; --button) {
        for (int kind = INPUT; kind <= FEATURE; ++kind) {
            for (int k = 0; k < field_count; ++k) {
                if (fields[k].kind == kind) add_field(l, &fields[k], button);
            }
        }
    }
    walk_below(l, -1, 0);
    free(fields);
    free(ranges);
}

static uint32_t bits_at(const uint8_t *bytes, uint32_t offset, uint32_t size)
{
    uint32_t v = 0;
    for (uint32_t k = 0; k < size; ++k) v |= (uint32_t)(bytes[(offset + k) >> 3] >> ((offset + k) & 7) & 1) << k;
    return v;
}

static int is_input(const struct pad_element *e) { return e->type <= kIOHIDElementTypeInput_ScanCodes; }

static int in_report(const struct layout *l, const struct pad_element *e, const uint8_t *report, CFIndex length)
{
    if (!is_input(e) || e->listed || e->size * e->count > 32) return 0;
    if (l->numbered && report[0] != e->report) return 0;
    return (CFIndex)((e->offset + e->size * e->count + 7) / 8) + (l->numbered != 0) <= length;
}

static int32_t integer_of(const struct pad_element *e, uint32_t v)
{
    uint32_t size = e->size * e->count;
    if (e->logical_min < 0 && size && size < 32 && v >> (size - 1)) v |= ~0u << size;
    return (int32_t)v;
}

static int32_t field_value(const struct layout *l, const struct pad_element *e, const uint8_t *report)
{
    return integer_of(e, bits_at(report + (l->numbered != 0), e->offset, e->size * e->count));
}

/* Pads */

static NSNumber *number(CFTypeRef value)
{
    return value && CFGetTypeID(value) == CFNumberGetTypeID() ? (NSNumber *)value : nil;
}

static int gives_usage(const struct pad_element *e)
{
    return e->type == kIOHIDElementTypeCollection &&
           (e->collection == kIOHIDElementCollectionTypeApplication || e->collection == kIOHIDElementCollectionTypePhysical);
}

static NSDictionary *complete(NSDictionary *identity, const struct layout *l)
{
    NSMutableDictionary *all = [identity mutableCopy];
    const struct pad_element *top = &l->elements[0];
    NSMutableArray *pairs = [NSMutableArray array];
    for (int k = 0; k < l->count; ++k) {
        NSDictionary *pair = @{ @kIOHIDDeviceUsagePageKey : @(l->elements[k].page), @kIOHIDDeviceUsageKey : @(l->elements[k].usage) };
        if (gives_usage(&l->elements[k]) && ![pairs containsObject:pair]) [pairs addObject:pair];
    }
    all[@kIOHIDPrimaryUsagePageKey] = @(top->page);
    all[@kIOHIDPrimaryUsageKey] = @(top->usage);
    all[@kIOHIDDeviceUsagePairsKey] = pairs;
    all[@kIOHIDMaxInputReportSizeKey] = @(l->longest[0]);
    all[@kIOHIDMaxOutputReportSizeKey] = @(l->longest[1]);
    all[@kIOHIDMaxFeatureReportSizeKey] = @(l->longest[2]);
    return all;
}

static const uint8_t wired_360[] = {
    0x05, 0x01, 0x09, 0x05, 0xa1, 0x01,
    0x05, 0x01, 0x09, 0x3a, 0xa1, 0x02, 0x75, 0x08, 0x95, 0x02, 0x09, 0x3f, 0x09, 0x3b, 0x81, 0x01,
    0x15, 0x00, 0x25, 0x01, 0x75, 0x01, 0x05, 0x09, 0x95, 0x0b,
    0x09, 0x0c, 0x09, 0x0d, 0x09, 0x0e, 0x09, 0x0f, 0x09, 0x09, 0x09, 0x0a, 0x09, 0x07, 0x09, 0x08, 0x09, 0x05, 0x09, 0x06, 0x09, 0x0b,
    0x81, 0x02, 0x95, 0x01, 0x81, 0x01, 0x95, 0x04, 0x19, 0x01, 0x29, 0x04, 0x81, 0x02,
    0x05, 0x01, 0x26, 0xff, 0x00, 0x75, 0x08, 0x95, 0x02, 0x09, 0x32, 0x09, 0x35, 0x81, 0x02,
    0x16, 0x00, 0x80, 0x26, 0xff, 0x7f, 0x75, 0x10, 0x95, 0x02,
    0x09, 0x01, 0xa1, 0x00, 0x09, 0x30, 0x09, 0x31, 0x81, 0x02, 0xc0,
    0x09, 0x01, 0xa1, 0x00, 0x09, 0x33, 0x09, 0x34, 0x81, 0x02, 0xc0,
    0x75, 0x08, 0x95, 0x06, 0x81, 0x01, 0xc0, 0xc0,
};

static enum family family_of(int vendor, int product)
{
    static const uint16_t xbox[] = {0x02e0, 0x02fd, 0x0b05, 0x0b0c, 0x0b13, 0x0b20, 0x0b21, 0x0b22};
    static const uint16_t sony[] = {0x09cc, 0x0ba0, 0x0ce6, 0x0df2};
    for (size_t k = 0; vendor == 0x045e && k < sizeof(xbox) / sizeof(*xbox); ++k) {
        if (product == xbox[k]) return FAMILY_XBOX;
    }
    for (size_t k = 0; vendor == 0x054c && k < sizeof(sony) / sizeof(*sony); ++k) {
        if (product == sony[k]) return FAMILY_SONY;
    }
    return FAMILY_OTHER;
}

static int translating(void)
{
    static int on = -1;
    if (on < 0) {
        const char *e = getenv("S32_PADS");
        on = !(e && !strcmp(e, "real"));
    }
    return on;
}

static struct pad *new_pad(const uint8_t *descriptor, size_t length, NSDictionary *identity, enum family family)
{
    struct pad *p = calloc(1, sizeof(*p));
    p->family = family;
    p->translated = family != FAMILY_OTHER && translating();
    p->wired = p->translated || descriptor == wired_360;
    if (p->translated) {
        read_layout(&p->source, descriptor, length);
        read_layout(&p->layout, wired_360, sizeof(wired_360));
        uint32_t location = [identity[@kIOHIDLocationIDKey] unsignedIntValue];
        identity = @{
            @kIOHIDTransportKey : @"USB", @kIOHIDVendorIDKey : @0x045e, @kIOHIDProductIDKey : @0x028e,
            @kIOHIDManufacturerKey : @"\u00a9Microsoft Corporation", @kIOHIDProductKey : @"Controller",
            @kIOHIDCountryCodeKey : @0, @kIOHIDLocationIDKey : @(location ? location : 0x53320000u + (uint32_t)pad_count),
            @kIOHIDReportDescriptorKey : [NSData dataWithBytes:wired_360 length:sizeof(wired_360)],
        };
    } else {
        read_layout(&p->layout, descriptor, length);
        NSMutableDictionary *with = [NSMutableDictionary dictionaryWithDictionary:identity];
        with[@kIOHIDReportDescriptorKey] = [NSData dataWithBytes:descriptor length:length];
        identity = with;
    }
    p->properties = complete(identity, &p->layout);
    p->values = calloc((size_t)p->layout.count, sizeof(*p->values));
    p->times = calloc((size_t)p->layout.count, sizeof(*p->times));
    return p;
}

static NSData *new_wired_report(const struct pad_state *s)
{
    uint8_t r[20] = {0, 20, (uint8_t)s->buttons, (uint8_t)(s->buttons >> 8), s->lt, s->rt};
    const int16_t axes[4] = {s->lx, s->ly, s->rx, s->ry};
    for (int k = 0; k < 4; ++k) {
        r[6 + 2 * k] = (uint8_t)axes[k];
        r[7 + 2 * k] = (uint8_t)((uint16_t)axes[k] >> 8);
    }
    return [[NSData alloc] initWithBytes:r length:sizeof(r)];
}

static int32_t onto(const struct pad_element *e, int32_t v, int32_t low, int32_t high)
{
    if (e->logical_max <= e->logical_min) return low;
    double part = (double)(v - e->logical_min) / (e->logical_max - e->logical_min);
    return low + (int32_t)lround(fmin(fmax(part, 0), 1) * (high - low));
}

static uint16_t hat_buttons(int32_t step)
{
    static const uint8_t around[8] = {UP, UP | RIGHT, RIGHT, DOWN | RIGHT, DOWN, DOWN | LEFT, LEFT, UP | LEFT};
    return step >= 0 && step < 8 ? around[step] : 0;
}

static int has_usage(const struct layout *l, uint32_t page, uint32_t usage)
{
    for (int k = 0; k < l->count; ++k) {
        if (l->elements[k].page == page && l->elements[k].usage == usage) return 1;
    }
    return 0;
}

static void set_button(struct pad_state *s, uint16_t button, int32_t down)
{
    s->buttons = down ? s->buttons | button : s->buttons & ~button;
}

static uint16_t button_named(enum family family, int sequential, uint32_t usage)
{
    static const uint16_t gapped[16] = {0, A_BUTTON, B_BUTTON, 0, X_BUTTON, Y_BUTTON, 0, LB, RB, 0, 0, BACK, START, GUIDE, LS, RS};
    static const uint16_t close[16] = {0, A_BUTTON, B_BUTTON, X_BUTTON, Y_BUTTON, LB, RB, BACK, START, LS, RS};
    static const uint16_t sony[16] = {0, X_BUTTON, A_BUTTON, B_BUTTON, Y_BUTTON, LB, RB, 0, 0, BACK, START, LS, RS, GUIDE};
    return usage < 16 ? (family == FAMILY_SONY ? sony : sequential ? close : gapped)[usage] : 0;
}

static void decode_fields(const struct pad *p, struct pad_state *s, const uint8_t *report, CFIndex length)
{
    const struct layout *l = &p->source;
    int sony = p->family == FAMILY_SONY;
    int second = !sony && has_usage(l, kHIDPage_GenericDesktop, kHIDUsage_GD_Rx);
    for (int k = 0; k < l->count; ++k) {
        const struct pad_element *e = &l->elements[k];
        if (!in_report(l, e, report, length)) continue;
        int32_t v = field_value(l, e, report);
        int16_t stick = (int16_t)onto(e, v, -32768, 32767);
        uint8_t pull = (uint8_t)onto(e, v, 0, 255);
        if (e->page == kHIDPage_GenericDesktop) switch (e->usage) {
        case kHIDUsage_GD_X: s->lx = stick; break;
        case kHIDUsage_GD_Y: s->ly = stick; break;
        case kHIDUsage_GD_Z: if (second) s->lt = pull; else s->rx = stick; break;
        case kHIDUsage_GD_Rz: if (second) s->rt = pull; else s->ry = stick; break;
        case kHIDUsage_GD_Rx: if (sony) s->lt = pull; else s->rx = stick; break;
        case kHIDUsage_GD_Ry: if (sony) s->rt = pull; else s->ry = stick; break;
        case kHIDUsage_GD_Hatswitch: s->buttons = (s->buttons & ~15) | hat_buttons(v - e->logical_min); break;
        case kHIDUsage_GD_SystemMainMenu: set_button(s, GUIDE, v); break;
        }
        else if (e->page == kHIDPage_Simulation && e->usage == kHIDUsage_Sim_Brake) s->lt = pull;
        else if (e->page == kHIDPage_Simulation && e->usage == kHIDUsage_Sim_Accelerator) s->rt = pull;
        else if (e->page == kHIDPage_Consumer && e->usage == kHIDUsage_Csmr_ACBack) set_button(s, BACK, v);
        else if (e->page == kHIDPage_Consumer && e->usage == kHIDUsage_Csmr_ACHome) set_button(s, GUIDE, v);
        else if (e->page == kHIDPage_Button) {
            uint16_t button = button_named(p->family, second, e->usage);
            if (button) set_button(s, button, v);
        }
    }
}

/* Once a host has asked for them, Sony's pads send their full reports over Bluetooth, which the descriptor calls vendor data. */
static int decode_full(const struct pad *p, struct pad_state *s, const uint8_t *report, CFIndex length)
{
    if (p->family != FAMILY_SONY || length < 13) return 0;
    const uint8_t *sticks, *pulls, *buttons;
    if (report[0] == 0x31) sticks = report + 2, pulls = report + 6, buttons = report + 9;
    else if (report[0] == 0x11) sticks = report + 3, buttons = report + 7, pulls = report + 10;
    else return 0;
    int16_t *axes[4] = {&s->lx, &s->ly, &s->rx, &s->ry};
    for (int k = 0; k < 4; ++k) *axes[k] = (int16_t)(sticks[k] * 257 - 32768);
    s->lt = pulls[0];
    s->rt = pulls[1];
    uint32_t held = (uint32_t)(buttons[0] >> 4 | buttons[1] << 4 | (buttons[2] & 3) << 12);
    s->buttons = hat_buttons(buttons[0] & 15);
    for (uint32_t k = 0; k < 14; ++k) {
        if (held >> k & 1) s->buttons |= button_named(FAMILY_SONY, 0, k + 1);
    }
    return 1;
}

/* Clients */

static int number_differs(NSDictionary *match, NSString *key, uint32_t value)
{
    NSNumber *n = number((CFTypeRef)match[key]);
    return n && [n unsignedIntValue] != value;
}

static int device_matches(const struct pad *p, NSDictionary *match)
{
    static NSString *const same[] = {@kIOHIDTransportKey, @kIOHIDVendorIDKey, @kIOHIDProductIDKey, @kIOHIDVersionNumberKey,
                                     @kIOHIDManufacturerKey, @kIOHIDProductKey, @kIOHIDSerialNumberKey, @kIOHIDLocationIDKey,
                                     @kIOHIDCountryCodeKey, @kIOHIDPrimaryUsagePageKey, @kIOHIDPrimaryUsageKey};
    if (![match isKindOfClass:[NSDictionary class]]) return 0;
    for (size_t k = 0; k < sizeof(same) / sizeof(*same); ++k) {
        id wanted = match[same[k]];
        if (wanted && ![wanted isEqual:p->properties[same[k]]]) return 0;
    }
    NSArray *pairs = match[@kIOHIDDeviceUsagePairsKey];
    if (!pairs) pairs = @[ match ];
    if (![pairs isKindOfClass:[NSArray class]]) return 0;
    for (NSDictionary *pair in pairs) {
        if (![pair isKindOfClass:[NSDictionary class]]) continue;
        for (NSDictionary *has in p->properties[@kIOHIDDeviceUsagePairsKey]) {
            if (!number_differs(pair, @kIOHIDDeviceUsagePageKey, [has[@kIOHIDDeviceUsagePageKey] unsignedIntValue]) &&
                !number_differs(pair, @kIOHIDDeviceUsageKey, [has[@kIOHIDDeviceUsageKey] unsignedIntValue]))
                return 1;
        }
    }
    return 0;
}

static int element_matches(const struct pad_element *e, NSDictionary *m)
{
    if (![m isKindOfClass:[NSDictionary class]]) return 0;
    const struct { NSString *key; int64_t value; } fields[] = {
        {@kIOHIDElementCookieKey, e->cookie}, {@kIOHIDElementTypeKey, e->type}, {@kIOHIDElementCollectionTypeKey, e->collection},
        {@kIOHIDElementUsagePageKey, e->page}, {@kIOHIDElementUsageKey, e->usage}, {@kIOHIDElementMinKey, e->logical_min},
        {@kIOHIDElementMaxKey, e->logical_max}, {@kIOHIDElementScaledMinKey, e->physical_min},
        {@kIOHIDElementScaledMaxKey, e->physical_max}, {@kIOHIDElementSizeKey, e->size * e->count},
        {@kIOHIDElementReportSizeKey, e->size}, {@kIOHIDElementReportCountKey, e->count}, {@kIOHIDElementReportIDKey, e->report},
        {@kIOHIDElementUnitKey, e->unit}, {@kIOHIDElementUnitExponentKey, e->unit_exponent},
        {@kIOHIDElementIsRelativeKey, e->flags >> 2 & 1}, {@kIOHIDElementIsWrappingKey, e->flags >> 3 & 1},
        {@kIOHIDElementIsNonLinearKey, e->flags >> 4 & 1}, {@kIOHIDElementHasPreferredStateKey, !(e->flags >> 5 & 1)},
        {@kIOHIDElementHasNullStateKey, e->flags >> 6 & 1}, {@kIOHIDElementIsArrayKey, is_array(e)},
        {@kIOHIDElementDuplicateIndexKey, (int64_t)e->duplicate - 1},
    };
    for (size_t k = 0; k < sizeof(fields) / sizeof(*fields); ++k) {
        NSNumber *n = m[fields[k].key];
        if (n && [n isKindOfClass:[NSNumber class]] && [n longLongValue] != fields[k].value) return 0;
    }
    NSNumber *low = m[@kIOHIDElementUsageMinKey], *high = m[@kIOHIDElementUsageMaxKey];
    return !(low && e->usage < [low unsignedIntValue]) && !(high && e->usage > [high unsignedIntValue]);
}

static struct pad_client *new_client(enum pad_client_kind kind, const void *owner, struct pad *p)
{
    struct pad_client *c = calloc(1, sizeof(*c));
    if (!c) s32_fatal("out of memory for a game pad");
    c->kind = kind;
    c->owner = owner;
    c->pad = p;
    c->devices = [[NSMutableArray alloc] init];
    c->values = [[NSMutableArray alloc] init];
    c->reports = [[NSMutableArray alloc] init];
    c->next = clients;
    clients = c;
    return c;
}

static void signal_client(struct pad_client *c)
{
    if (c && c->port) iokit_post(c->port);
    if (!c || !c->source) return;
    CFRunLoopSourceSignal(c->source);
    CFRunLoopWakeUp(c->loop);
}

static void drop_source(struct pad_client *c)
{
    if (c->source) {
        CFRunLoopSourceInvalidate(c->source);
        CFRelease(c->source);
        CFRelease(c->loop);
        CFRelease(c->mode);
    }
    c->source = NULL;
    c->loop = NULL;
    c->mode = NULL;
    if (c->kind != PAD_DEVICE) return;
    [c->values removeAllObjects];
    [c->reports removeAllObjects];
}

static void client_perform(void *info);

static void add_source(struct pad_client *c, CFRunLoopRef loop, CFStringRef mode)
{
    if (c->source && c->loop != loop) drop_source(c);
    if (!c->source) {
        CFRunLoopSourceContext context = {.info = c, .perform = client_perform};
        c->source = CFRunLoopSourceCreate(NULL, c->kind != PAD_MANAGER, &context);
        c->loop = (CFRunLoopRef)CFRetain(loop);
    }
    CFRunLoopAddSource(loop, c->source, mode);
    CFRetain(mode);
    if (c->mode) CFRelease(c->mode);
    c->mode = mode;
    signal_client(c);
}

static void set_open(struct pad_client *c, int open)
{
    c->open = open;
    if (open) return;
    [c->values removeAllObjects];
    [c->reports removeAllObjects];
}

static void unschedule(struct pad_client *c)
{
    for (S32PadDevice *d in c->devices) drop_source(d->client);
    drop_source(c);
}

static void free_client(struct pad_client *c)
{
    pthread_mutex_lock(&lock);
    struct pad_client **at = &clients;
    while (*at != c) at = &(*at)->next;
    *at = c->next;
    if (c->source) unschedule(c);
    for (S32PadDevice *d in c->devices) {
        if (c->open) set_open(d->client, 0);
        d->client->of = NULL;
    }
    pthread_mutex_unlock(&lock);
    [c->devices release];
    [c->values release];
    [c->reports release];
    if (c->match) CFRelease(c->match);
    if (c->match_values) CFRelease(c->match_values);
    free(c);
}

/* The program has let go of the manager when only the client still holds it. As with IOKit's, one that is scheduled lives until it
   has reported the devices it began with. */
static const void *end_if_released(struct pad_client *m)
{
    if (!m || m->kind != PAD_MANAGER || m->busy || CFGetRetainCount(m->owner) > 1) return NULL;
    for (S32PadDevice *d in m->source ? m->devices : nil) {
        if (d->client->first && !d->client->found && !d->client->gone) return NULL;
    }
    const void *manager = m->owner;
    free_client(m);
    __atomic_sub_fetch(&pads_managers, 1, __ATOMIC_RELAXED);
    return manager;
}

static void let_go(const void *manager)
{
    if (!manager) return;
    objc_removeAssociatedObjects((id)manager);
    CFRelease(manager);
}

static struct pad_client *client_at(const void *at)
{
    struct pad_client *c = clients;
    while (c && c != at) c = c->next;
    return c;
}

static struct pad_client *client_owned_by(const void *owner)
{
    struct pad_client *c = clients;
    while (c && c->owner != owner) c = c->next;
    return c;
}

void pads_manager_released(const void *manager)
{
    pthread_mutex_lock(&lock);
    const void *ended = end_if_released(client_owned_by(manager));
    pthread_mutex_unlock(&lock);
    let_go(ended);
}

static void replace_array(CFArrayRef *slot, CFArrayRef with)
{
    CFArrayRef old = *slot;
    *slot = with ? CFArrayCreateCopy(NULL, with) : NULL;
    if (old) CFRelease(old);
}

static int manager_wants(const struct pad_client *c, const struct pad *p)
{
    if (!c->matching || p->gone) return 0;
    if (!c->match) return 1;
    for (NSDictionary *d in (NSArray *)c->match) {
        if (device_matches(p, d)) return 1;
    }
    return 0;
}

static S32PadDevice *new_device(struct pad *p)
{
    S32PadDevice *d = [[S32PadDevice alloc] init];
    size_t count = (size_t)p->layout.count;
    d->pad = p;
    d->service = p->service;
    d->properties = [p->properties mutableCopy];
    d->elements = calloc(count, sizeof(*d->elements));
    d->shown = calloc(count, sizeof(*d->shown));
    for (size_t k = 0; k < count; ++k) {
        S32PadElement *e = [[S32PadElement alloc] init];
        e->element = &p->layout.elements[k];
        e->device = d;
        d->elements[k] = e;
    }
    d->client = new_client(PAD_DEVICE, d, p);
    d->client->gone = p->gone;
    return d;
}

static void add_device(struct pad_client *m, struct pad *p)
{
    if (!manager_wants(m, p)) return;
    for (S32PadDevice *d in m->devices) {
        if (d->pad == p && !d->client->gone) return;
    }
    S32PadDevice *d = new_device(p);
    d->client->of = m;
    d->client->open = m->open;
    replace_array(&d->client->match_values, m->match_values);
    if (m->source) add_source(d->client, m->loop, m->mode);
    [m->devices addObject:d];
    [d release];
    signal_client(m);
}

static int client_wants(const struct pad_client *c, const struct pad_element *e)
{
    if (c->kind == PAD_QUEUE) return c->wanted[e->cookie - 1];
    if (!c->match_values) return 1;
    for (NSDictionary *d in (NSArray *)c->match_values) {
        if (element_matches(e, d)) return 1;
    }
    return 0;
}

static int listens(const struct pad_client *c, const struct pad *p, enum pad_callback kind)
{
    if (c->kind == PAD_MANAGER || c->pad != p || !c->open) return 0;
    if (c->kind == PAD_QUEUE) return kind == PAD_VALUE && c->of->open && !c->of->gone;
    return c->source && !c->gone && (c->targets[kind] || (c->of && c->of->targets[kind]));
}

static void push_value(struct pad_client *c, S32PadValue *v)
{
    if (c->kind == PAD_QUEUE) {
        if ((CFIndex)[c->values count] < c->depth) [c->values addObject:v];
        return;
    }
    if ([c->values count] >= MOST_EVENTS) {
        NSUInteger k = [c->values indexOfObjectPassingTest:^BOOL(S32PadValue *old, NSUInteger i, BOOL *stop) {
            return old->element == v->element;
        }];
        [c->values removeObjectAtIndex:k == NSNotFound ? 0 : k];
    }
    [c->values addObject:v];
}

static S32PadValue *new_value(NSObject *element, uint64_t time, const uint8_t *bytes, size_t length)
{
    S32PadValue *v = [[S32PadValue alloc] init];
    v->element = (S32PadElement *)[element retain];
    v->time = time;
    v->bytes = [[NSData alloc] initWithBytes:bytes length:length];
    return v;
}

static size_t element_length(const struct pad_element *e) { return (e->size * e->count + 7) / 8; }

static void report_came(struct pad *p, const uint8_t *report, CFIndex length)
{
    if (length <= 0 || length > LONGEST_REPORT) return;
    uint64_t now = mach_absolute_time();
    NSData *r = nil;
    pthread_mutex_lock(&lock);
    int heard = 0;
    for (struct pad_client *c = clients; c; c = c->next) {
        heard |= listens(c, p, PAD_VALUE);
        if (!listens(c, p, PAD_REPORT)) continue;
        if (!r) r = [[NSData alloc] initWithBytes:report length:(NSUInteger)length];
        if ([c->reports count] >= MOST_REPORTS) [c->reports removeObjectAtIndex:0];
        [c->reports addObject:r];
        signal_client(c);
    }
    /* IOHIDFamily goes through the elements of a report from the last to the first. */
    for (int k = p->layout.count - 1; k >= 0; --k) {
        struct pad_element *e = &p->layout.elements[k];
        if (!in_report(&p->layout, e, report, length)) continue;
        int32_t v = field_value(&p->layout, e, report);
        if (v == p->values[k] && !(v && (e->flags & RELATIVE))) continue;
        p->values[k] = v;
        p->times[k] = now;
        for (struct pad_client *c = heard ? clients : NULL; c; c = c->next) {
            if (!listens(c, p, PAD_VALUE) || !client_wants(c, e)) continue;
            S32PadDevice *d = (S32PadDevice *)(c->kind == PAD_QUEUE ? c->of : c)->owner;
            S32PadValue *value = new_value(d->elements[k], now, (const uint8_t *)&v, element_length(e));
            push_value(c, value);
            [value release];
            signal_client(c);
        }
    }
    memcpy(p->last, report, (size_t)length);
    p->last_length = length;
    pthread_mutex_unlock(&lock);
    [r release];
}

static void raw_report(struct pad *p, const uint8_t *report, CFIndex length)
{
    if (length <= 0 || length > LONGEST_REPORT) return;
    if (!p->translated) {
        report_came(p, report, length);
        return;
    }
    struct pad_state next = p->state;
    if (!decode_full(p, &next, report, length)) decode_fields(p, &next, report, length);
    if (!memcmp(&next, &p->state, sizeof(next))) return;
    p->state = next;
    if (next.buttons && !p->used) {
        p->used = 1;
        s32_note("hid: the first button of the game pad %04x:%04x is pressed", p->vendor, p->product);
    }
    NSData *r = new_wired_report(&next);
    report_came(p, [r bytes], (CFIndex)[r length]);
    [r release];
}

/* The first two bytes of every report, a zero and its length, are elements too. A program finds them set, as after the report
   that a pad sends when it is connected, and never sees them change. */
static void first_report(struct pad *p)
{
    NSData *r = new_wired_report(&p->state);
    for (int k = 0; k < p->layout.count; ++k) {
        if (in_report(&p->layout, &p->layout.elements[k], [r bytes], (CFIndex)[r length]))
            p->values[k] = field_value(&p->layout, &p->layout.elements[k], [r bytes]);
    }
    [r release];
}

static void connect_pad(struct pad *p, int connected)
{
    uint32_t left = p->service;
    if (connected) p->service = iokit_add_device(p, (CFDictionaryRef)p->properties);
    else iokit_device_gone(left);
    pthread_mutex_lock(&lock);
    p->gone = !connected;
    p->used = 0;
    memset(&p->state, 0, sizeof(p->state));
    memset(p->values, 0, (size_t)p->layout.count * sizeof(*p->values));
    if (p->wired) first_report(p);
    for (struct pad_client *c = clients; c; c = c->next) {
        if (connected && c->kind == PAD_MANAGER) add_device(c, p);
        if (connected || c->kind != PAD_DEVICE || c->pad != p || c->gone) continue;
        c->gone = 1;
        signal_client(c);
        signal_client(c->of);
    }
    pthread_mutex_unlock(&lock);
    if (connected) iokit_device_came(p->service);
}

static void add_pad(struct pad *p)
{
    pthread_mutex_lock(&lock);
    if (pad_count < MOST_PADS) {
        pads[pad_count] = p;
        __atomic_store_n(&pad_count, pad_count + 1, __ATOMIC_RELAXED);
    }
    pthread_mutex_unlock(&lock);
    connect_pad(p, 1);
}

/* A manager lets go of a device that went away once everybody has been told. */
static void forget(struct pad_client *c)
{
    pthread_mutex_lock(&lock);
    S32PadDevice *d = nil;
    if (c->of && c->gone && c->left && (c->lost || !c->source)) {
        d = [(S32PadDevice *)c->owner retain];
        [c->of->devices removeObjectIdenticalTo:d];
        c->of = NULL;
    }
    pthread_mutex_unlock(&lock);
    [d release];
}

static void manager_perform(struct pad_client *c, CFRunLoopSourceRef source)
{
    for (;;) {
        S32PadDevice *d = nil;
        pthread_mutex_lock(&lock);
        for (S32PadDevice *each in c->source == source ? c->devices : nil) {
            if (each->client->gone ? each->client->left : each->client->found) continue;
            d = [each retain];
            break;
        }
        int gone = d && d->client->gone, told = d && d->client->found;
        if (gone) d->client->left = 1;
        else if (d) d->client->found = 1;
        struct iokit_target *t = c->targets[gone ? PAD_LOST : PAD_FOUND];
        pthread_mutex_unlock(&lock);
        if (!d) break;
        if (t && gone == told) pads_call(t, gone ? PAD_LOST : PAD_FOUND, c->owner, d);
        forget(d->client);
        [d release];
    }
}

static id take(NSMutableArray *from)
{
    id first = [from count] ? [from[0] retain] : nil;
    if (first) [from removeObjectAtIndex:0];
    return first;
}

/* The program may have closed or unscheduled the device in its callback. */
static struct iokit_target *target_now(struct pad_client *c, CFRunLoopSourceRef source, enum pad_callback kind)
{
    pthread_mutex_lock(&lock);
    struct iokit_target *t = c->source == source && c->open ? c->targets[kind] : NULL;
    pthread_mutex_unlock(&lock);
    return t;
}

static void call_device(struct pad_client *c, struct iokit_target *t, NSData *r, S32PadValue *v, uint32_t buffer, CFIndex size)
{
    if (r) pads_call_report(t, c->owner, c->pad->layout.numbered ? *(const uint8_t *)[r bytes] : 0, buffer, size, [r bytes], (CFIndex)[r length]);
    else pads_call(t, v ? PAD_VALUE : PAD_LOST, c->owner, v);
}

static void device_perform(struct pad_client *c, CFRunLoopSourceRef source)
{
    pthread_mutex_lock(&lock);
    NSUInteger most = [c->reports count] + [c->values count] + 1;
    pthread_mutex_unlock(&lock);
    for (NSUInteger n = 0;; ++n) {
        pthread_mutex_lock(&lock);
        int there = c->source == source;
        if (there && n == most) signal_client(c);
        NSData *r = there && n < most ? take(c->reports) : nil;
        S32PadValue *v = there && n < most && !r ? take(c->values) : nil;
        int lost = there && n < most && !r && !v && c->gone && !c->lost;
        if (lost) c->lost = 1;
        enum pad_callback kind = r ? PAD_REPORT : v ? PAD_VALUE : PAD_LOST;
        struct iokit_target *managers = c->of && !lost ? c->of->targets[kind] : NULL, *t = c->targets[kind];
        uint32_t buffer = c->buffer;
        CFIndex size = c->buffer_size;
        pthread_mutex_unlock(&lock);
        if (!r && !v && !lost) break;
        if (managers) {
            call_device(c, managers, r, v, 0, 0);
            t = target_now(c, source, kind);
        }
        if (t) call_device(c, t, r, v, buffer, size);
        [r release];
        [v release];
    }
    forget(c);
}

static void queue_perform(struct pad_client *c, CFRunLoopSourceRef source)
{
    pthread_mutex_lock(&lock);
    struct iokit_target *t = c->source == source && [c->values count] ? c->targets[PAD_AVAILABLE] : NULL;
    pthread_mutex_unlock(&lock);
    if (t) pads_call(t, PAD_AVAILABLE, c->owner, NULL);
}

static void client_perform(void *info)
{
    pthread_mutex_lock(&lock);
    struct pad_client *c = client_at(info);
    const void *ended = c ? end_if_released(c->kind == PAD_MANAGER ? c : c->of) : NULL;
    c = client_at(info);
    CFRunLoopSourceRef source = c && c->source ? (CFRunLoopSourceRef)CFRetain(c->source) : NULL;
    id owner = source && c->kind != PAD_MANAGER ? [(id)c->owner retain] : nil;
    if (source) ++c->busy;
    pthread_mutex_unlock(&lock);
    let_go(ended);
    if (!source) return;
    if (c->kind == PAD_MANAGER) manager_perform(c, source);
    else if (c->kind == PAD_DEVICE) device_perform(c, source);
    else queue_perform(c, source);
    CFRelease(source);
    pthread_mutex_lock(&lock);
    --c->busy;
    ended = end_if_released(c);
    pthread_mutex_unlock(&lock);
    let_go(ended);
    [owner release];
}

struct pad_client *pads_manager(IOHIDManagerRef manager)
{
    pads_start();
    pthread_mutex_lock(&lock);
    struct pad_client *c = client_owned_by(manager);
    if (!c) {
        c = new_client(PAD_MANAGER, CFRetain(manager), NULL);
        __atomic_add_fetch(&pads_managers, 1, __ATOMIC_RELAXED);
    }
    pthread_mutex_unlock(&lock);
    return c;
}

void pads_client_match(struct pad_client *c, CFArrayRef dictionaries)
{
    pthread_mutex_lock(&lock);
    NSMutableArray *old = c->devices;
    for (S32PadDevice *d in old) d->client->of = NULL;
    c->devices = [[NSMutableArray alloc] init];
    replace_array(&c->match, dictionaries);
    c->matching = 1;
    for (int k = 0; k < pad_count; ++k) add_device(c, pads[k]);
    for (S32PadDevice *d in c->devices) d->client->first = 1;
    pthread_mutex_unlock(&lock);
    [old release];
}

void pads_client_match_values(struct pad_client *c, CFArrayRef dictionaries)
{
    pthread_mutex_lock(&lock);
    replace_array(&c->match_values, dictionaries);
    for (S32PadDevice *d in c->devices) replace_array(&d->client->match_values, dictionaries);
    pthread_mutex_unlock(&lock);
}

void pads_client_callback(struct pad_client *c, enum pad_callback kind, struct iokit_target *target)
{
    pthread_mutex_lock(&lock);
    c->targets[kind] = target;
    pthread_mutex_unlock(&lock);
}

void pads_client_buffer(struct pad_client *c, uint32_t buffer, CFIndex size)
{
    pthread_mutex_lock(&lock);
    c->buffer = buffer;
    c->buffer_size = size;
    pthread_mutex_unlock(&lock);
}

void pads_client_open(struct pad_client *c, int open)
{
    pthread_mutex_lock(&lock);
    if (c->kind == PAD_MANAGER && !open && c->source) unschedule(c);
    if (c->open != open) {
        for (S32PadDevice *d in c->devices) set_open(d->client, open);
    }
    set_open(c, open);
    pthread_mutex_unlock(&lock);
}

void pads_client_schedule(struct pad_client *c, CFRunLoopRef loop, CFStringRef mode, int on)
{
    pthread_mutex_lock(&lock);
    if (on) {
        add_source(c, loop, mode);
        for (S32PadDevice *d in c->devices) add_source(d->client, loop, mode);
    } else if (c->source && (c->kind != PAD_MANAGER || (CFEqual(c->loop, loop) && CFEqual(c->mode, mode)))) {
        unschedule(c);
    }
    pthread_mutex_unlock(&lock);
}

CFSetRef pads_copy_devices(struct pad_client *c, CFSetRef host)
{
    NSMutableSet *all = [[NSMutableSet alloc] init];
    for (id d in (NSSet *)host) {
        if (!pads_hide((IOHIDDeviceRef)d)) [all addObject:d];
    }
    pthread_mutex_lock(&lock);
    for (S32PadDevice *d in c->devices) {
        if (!d->client->gone) [all addObject:d];
    }
    pthread_mutex_unlock(&lock);
    if ([all count]) return (CFSetRef)all;
    [all release];
    return host ? CFSetCreate(NULL, NULL, 0, &kCFTypeSetCallBacks) : NULL;
}

/* Devices, elements and values */

static struct pad *pad_behind(const void *device) { return ((S32PadDevice *)device)->pad; }

CFTypeRef pad_property(const void *device, CFStringRef key)
{
    pthread_mutex_lock(&lock);
    CFTypeRef value = (CFTypeRef)((S32PadDevice *)device)->properties[(NSString *)key];
    pthread_mutex_unlock(&lock);
    return value;
}

void pad_set_property(const void *device, CFStringRef key, CFTypeRef value)
{
    pthread_mutex_lock(&lock);
    ((S32PadDevice *)device)->properties[(NSString *)key] = (id)value;
    pthread_mutex_unlock(&lock);
}

int pad_conforms(const void *device, uint32_t page, uint32_t usage)
{
    const struct layout *l = &pad_behind(device)->layout;
    for (int k = 0; k < l->count; ++k) {
        if (gives_usage(&l->elements[k]) && l->elements[k].page == page && l->elements[k].usage == usage) return 1;
    }
    return 0;
}

CFArrayRef pad_copy_elements(const void *device, CFDictionaryRef matching)
{
    S32PadDevice *d = (S32PadDevice *)device;
    NSMutableArray *found = [[NSMutableArray alloc] init];
    const struct layout *l = &d->pad->layout;
    for (int k = 0; k < l->count; ++k) {
        int at = l->walk[k];
        if (!matching || element_matches(&l->elements[at], (NSDictionary *)matching)) [found addObject:d->elements[at]];
    }
    return (CFArrayRef)found;
}

IOReturn pad_get_report(const void *device, uint32_t type, uint32_t report, uint8_t *bytes, CFIndex *length)
{
    struct pad *p = pad_behind(device);
    IOReturn r = kIOReturnUnsupported;
    pthread_mutex_lock(&lock);
    if (type == kIOHIDReportTypeInput && p->last_length && (p->layout.numbered ? p->last[0] : 0) == report) {
        r = p->last_length <= *length ? kIOReturnSuccess : kIOReturnOverrun;
        if (r == kIOReturnSuccess) memcpy(bytes, p->last, (size_t)p->last_length);
        *length = p->last_length;
    }
    pthread_mutex_unlock(&lock);
    return r;
}

static int belongs(S32PadDevice *d, const void *element)
{
    const struct pad_element *e = pad_element_info(element);
    return ((S32PadElement *)element)->device == d && e->type != kIOHIDElementTypeCollection && e->size * e->count <= 32;
}

/* Stays valid until the element has another value, as IOKit's does. */
const void *pad_current_value(const void *device, const void *element)
{
    S32PadDevice *d = (S32PadDevice *)device;
    const struct pad_element *e = pad_element_info(element);
    if (!belongs(d, element)) return NULL;
    if (d->pad->input) hid_input_poll();
    pthread_mutex_lock(&lock);
    int k = (int)e->cookie - 1;
    S32PadValue *old = (S32PadValue *)d->shown[k], *now = old;
    if (!old || old->time != d->pad->times[k] || pad_value_integer(old) != d->pad->values[k]) {
        now = new_value(d->elements[k], d->pad->times[k], (const uint8_t *)&d->pad->values[k], element_length(e));
        d->shown[k] = now;
    } else {
        old = nil;
    }
    pthread_mutex_unlock(&lock);
    [old release];
    return now;
}

/* The runtime's keyboard has lights to set, which nobody sees. */
IOReturn pad_set_value(const void *device, const void *element, const void *value)
{
    S32PadDevice *d = (S32PadDevice *)device;
    const struct pad_element *e = pad_element_info(element);
    if (!d->client->open) return kIOReturnNotOpen;
    if (!belongs(d, element) || is_input(e)) return kIOReturnBadArgument;
    if (!d->pad->input) return kIOReturnUnsupported;
    pthread_mutex_lock(&lock);
    d->pad->values[e->cookie - 1] = pad_value_integer(value);
    d->pad->times[e->cookie - 1] = mach_absolute_time();
    pthread_mutex_unlock(&lock);
    return kIOReturnSuccess;
}

const void *pad_element_with(const void *device, uint32_t cookie)
{
    S32PadDevice *d = (S32PadDevice *)device;
    return cookie && cookie <= (uint32_t)d->pad->layout.count ? d->elements[cookie - 1] : NULL;
}

const void *pad_element_device(const void *element) { return ((S32PadElement *)element)->device; }

const void *pad_element_parent(const void *element)
{
    S32PadElement *e = (S32PadElement *)element;
    return e->device && e->element->parent >= 0 ? e->device->elements[e->element->parent] : NULL;
}

CFArrayRef pad_element_children(const void *element)
{
    S32PadElement *e = (S32PadElement *)element;
    if (!e->device || e->element->type != kIOHIDElementTypeCollection) return NULL;
    static char key;
    NSMutableArray *children = objc_getAssociatedObject(e, &key);
    if (children) return (CFArrayRef)children;
    children = [NSMutableArray array];
    const struct layout *l = &e->device->pad->layout;
    for (int k = 0; k < l->count; ++k) {
        if (l->elements[k].parent == (int)e->element->cookie - 1) [children addObject:e->device->elements[k]];
    }
    objc_setAssociatedObject(e, &key, children, OBJC_ASSOCIATION_RETAIN);
    return (CFArrayRef)children;
}

CFTypeRef pad_element_property(const void *element, CFStringRef key) { return (CFTypeRef)((S32PadElement *)element)->properties[(NSString *)key]; }

void pad_element_set_property(const void *element, CFStringRef key, CFTypeRef value)
{
    S32PadElement *e = (S32PadElement *)element;
    if (!e->properties) e->properties = [[NSMutableDictionary alloc] init];
    e->properties[(NSString *)key] = (id)value;
}

const void *pad_value_create(const void *element, uint64_t time, const uint8_t *bytes, CFIndex length)
{
    return new_value((NSObject *)element, time, bytes, (size_t)length);
}

const void *pad_value_create_integer(const void *element, uint64_t time, int32_t integer)
{
    size_t length = element_length(pad_element_info(element));
    return new_value((NSObject *)element, time, (const uint8_t *)&integer, length < 4 ? length : 4);
}

const void *pad_value_element(const void *value) { return ((S32PadValue *)value)->element; }
uint64_t pad_value_time(const void *value) { return ((S32PadValue *)value)->time; }
CFDataRef pad_value_bytes(const void *value) { return (CFDataRef)((S32PadValue *)value)->bytes; }

int32_t pad_value_integer(const void *value)
{
    S32PadValue *v = (S32PadValue *)value;
    const struct pad_element *e = v->element->element;
    uint32_t bits = 0;
    [v->bytes getBytes:&bits length:MIN([v->bytes length], sizeof(bits))];
    if (e->size * e->count < 32) bits &= (1u << e->size * e->count) - 1;
    return integer_of(e, bits);
}

static double calibration(S32PadElement *e, CFStringRef key) { return [number(pad_element_property(e, key)) doubleValue]; }

double pad_value_scaled(const void *value, uint32_t scale)
{
    S32PadElement *e = ((S32PadValue *)value)->element;
    const struct pad_element *info = e->element;
    double v = pad_value_integer(value), low = info->logical_min, high = info->logical_max;
    double to_low = info->physical_min, to_high = info->physical_max;
    double step = 0;
    if (scale == kIOHIDValueScaleTypeCalibrated && e->properties) {
        double from = calibration(e, CFSTR(kIOHIDElementCalibrationMinKey)), to = calibration(e, CFSTR(kIOHIDElementCalibrationMaxKey));
        to_low = from != to ? from : -1;
        to_high = from != to ? to : 1;
        from = calibration(e, CFSTR(kIOHIDElementCalibrationSaturationMinKey));
        to = calibration(e, CFSTR(kIOHIDElementCalibrationSaturationMaxKey));
        if (from != to) {
            if (v <= from) return to_low;
            if (v >= to) return to_high;
            low = from;
            high = to;
        }
        from = calibration(e, CFSTR(kIOHIDElementCalibrationDeadZoneMinKey));
        to = calibration(e, CFSTR(kIOHIDElementCalibrationDeadZoneMaxKey));
        if (from != to) {
            double middle = to_low + (to_high - to_low) / 2;
            if (v < from) high = from, to_high = middle;
            else if (v > to) low = to, to_low = middle;
            else return middle;
        }
        step = calibration(e, CFSTR(kIOHIDElementCalibrationGranularityKey));
    }
    double result = high == low ? to_low : (v - low) * (to_high - to_low) / (high - low) + to_low;
    return step ? step * (double)llround(result / step) : result;
}

static NSDictionary *describe(const struct pad_element *e)
{
    NSMutableDictionary *d = [NSMutableDictionary dictionaryWithDictionary:@{
        @kIOHIDElementCookieKey : @(e->cookie), @kIOHIDElementTypeKey : @(e->type), @kIOHIDElementUsagePageKey : @(e->page),
        @kIOHIDElementUsageKey : @(e->usage), @kIOHIDElementReportIDKey : @(e->report)}];
    if (e->type == kIOHIDElementTypeCollection) {
        d[@kIOHIDElementCollectionTypeKey] = @(e->collection);
        return d;
    }
    [d addEntriesFromDictionary:@{
        @kIOHIDElementMinKey : @(e->logical_min), @kIOHIDElementMaxKey : @(e->logical_max),
        @kIOHIDElementScaledMinKey : @(e->physical_min), @kIOHIDElementScaledMaxKey : @(e->physical_max),
        @kIOHIDElementSizeKey : @(e->size * e->count), @kIOHIDElementReportSizeKey : @(e->size),
        @kIOHIDElementReportCountKey : @(e->count), @kIOHIDElementUnitKey : @(e->unit), @kIOHIDElementUnitExponentKey : @(e->unit_exponent),
        @kIOHIDElementIsArrayKey : @((BOOL)is_array(e)), @kIOHIDElementIsRelativeKey : @((BOOL)((e->flags & RELATIVE) != 0)),
        @kIOHIDElementIsWrappingKey : @((BOOL)(e->flags >> 3 & 1)), @kIOHIDElementIsNonLinearKey : @((BOOL)(e->flags >> 4 & 1)),
        @kIOHIDElementHasPreferredStateKey : @((BOOL)!(e->flags >> 5 & 1)), @kIOHIDElementHasNullStateKey : @((BOOL)(e->flags >> 6 & 1))}];
    if (e->duplicate) d[@kIOHIDElementDuplicateIndexKey] = @(e->duplicate - 1);
    return d;
}

CFDictionaryRef pad_element_copy_description(const void *element)
{
    return (CFDictionaryRef)[describe(pad_element_info(element)) retain];
}

static NSArray *described_below(const struct layout *l, int parent)
{
    NSMutableArray *all = [NSMutableArray array];
    for (int k = 0; k < l->count; ++k) {
        if (l->elements[k].parent != parent) continue;
        NSMutableDictionary *d = (NSMutableDictionary *)describe(&l->elements[k]);
        if (l->elements[k].type == kIOHIDElementTypeCollection) d[@kIOHIDElementKey] = described_below(l, k);
        [all addObject:d];
    }
    return all;
}

/* What the I/O Registry says of the device, its elements in one another among it. */
CFDictionaryRef pad_copy_registry_properties(struct pad *p)
{
    @autoreleasepool {
        NSMutableDictionary *all = [p->properties mutableCopy];
        all[@kIOHIDElementKey] = described_below(&p->layout, -1);
        all[@"HIDDefaultBehavior"] = @"";
        return (CFDictionaryRef)all;
    }
}

/* Transactions */

const void *pad_transaction(const void *object) { return pad_kind(object, [S32PadTransaction class]); }

const void *pad_transaction_create(const void *device, uint32_t direction)
{
    S32PadTransaction *t = [[S32PadTransaction alloc] init];
    t->device = [(S32PadDevice *)device retain];
    t->direction = direction;
    t->values = [[NSMutableDictionary alloc] init];
    t->defaults = [[NSMutableDictionary alloc] init];
    return t;
}

const void *pad_transaction_device(const void *transaction) { return ((S32PadTransaction *)transaction)->device; }

uint32_t pad_transaction_direction(const void *transaction, int64_t set)
{
    S32PadTransaction *t = (S32PadTransaction *)transaction;
    if (set >= 0) t->direction = (uint32_t)set;
    return t->direction;
}

static NSNumber *in_transaction(S32PadTransaction *t, const void *element)
{
    return element && ((S32PadElement *)element)->device == t->device ? @(pad_element_info(element)->cookie) : nil;
}

void pad_transaction_element(const void *transaction, const void *element, int add)
{
    S32PadTransaction *t = (S32PadTransaction *)transaction;
    NSNumber *cookie = in_transaction(t, element);
    if (!cookie) return;
    if (!add) {
        [t->values removeObjectForKey:cookie];
        [t->defaults removeObjectForKey:cookie];
    } else if (!t->values[cookie]) {
        t->values[cookie] = [NSNull null];
    }
}

int pad_transaction_contains(const void *transaction, const void *element)
{
    S32PadTransaction *t = (S32PadTransaction *)transaction;
    NSNumber *cookie = in_transaction(t, element);
    return cookie && t->values[cookie];
}

void pad_transaction_set(const void *transaction, const void *element, const void *value, uint32_t options)
{
    S32PadTransaction *t = (S32PadTransaction *)transaction;
    NSNumber *cookie = in_transaction(t, element);
    if (!cookie || !t->values[cookie]) return;
    if (options & kIOHIDTransactionOptionDefaultOutputValue) {
        t->defaults[cookie] = (id)value;
        return;
    }
    const S32PadValue *v = value;
    S32PadValue *copy = new_value(v->element, v->time, [v->bytes bytes], [v->bytes length]);
    t->values[cookie] = copy;
    [copy release];
}

const void *pad_transaction_get(const void *transaction, const void *element, uint32_t options)
{
    S32PadTransaction *t = (S32PadTransaction *)transaction;
    NSNumber *cookie = in_transaction(t, element);
    id value = cookie ? (options & kIOHIDTransactionOptionDefaultOutputValue ? t->defaults : t->values)[cookie] : nil;
    return value == [NSNull null] ? nil : value;
}

void pad_transaction_clear(const void *transaction)
{
    [((S32PadTransaction *)transaction)->values removeAllObjects];
    [((S32PadTransaction *)transaction)->defaults removeAllObjects];
}

IOReturn pad_transaction_commit(const void *transaction)
{
    S32PadTransaction *t = (S32PadTransaction *)transaction;
    IOReturn result = kIOReturnSuccess;
    for (NSNumber *cookie in [t->values allKeys]) {
        const void *element = pad_element_with(t->device, [cookie unsignedIntValue]);
        if (t->direction == kIOHIDTransactionDirectionTypeInput) {
            const void *now = pad_current_value(t->device, element);
            if (now) t->values[cookie] = (id)now;
            continue;
        }
        id value = t->values[cookie];
        if (value == [NSNull null]) value = t->defaults[cookie];
        IOReturn r = value ? pad_set_value(t->device, element, value) : kIOReturnSuccess;
        if (result == kIOReturnSuccess) result = r;
    }
    if (t->direction == kIOHIDTransactionDirectionTypeOutput) pad_transaction_clear(t);
    return result;
}

/* Queues */

const void *pad_queue_create(const void *device, CFIndex depth)
{
    S32PadQueue *q = [[S32PadQueue alloc] init];
    q->device = [(S32PadDevice *)device retain];
    pthread_mutex_lock(&lock);
    q->client = new_client(PAD_QUEUE, q, q->device->pad);
    q->client->of = q->device->client;
    q->client->depth = depth;
    pthread_mutex_unlock(&lock);
    return q;
}

const void *pad_queue_device(struct pad_client *q) { return q->of->owner; }

CFIndex pad_queue_depth(struct pad_client *q, CFIndex set)
{
    pthread_mutex_lock(&lock);
    if (set >= 0) q->depth = set;
    CFIndex depth = q->depth;
    pthread_mutex_unlock(&lock);
    return depth;
}

static int of_pad(struct pad_client *q, const void *element)
{
    S32PadDevice *d = ((S32PadElement *)element)->device;
    return d && d->pad == q->pad;
}

void pad_queue_element(struct pad_client *q, const void *element, int add)
{
    if (!of_pad(q, element)) return;
    pthread_mutex_lock(&lock);
    q->wanted[pad_element_info(element)->cookie - 1] = (uint8_t)add;
    pthread_mutex_unlock(&lock);
}

void pads_client_port(struct pad_client *c, mach_port_t port)
{
    pthread_mutex_lock(&lock);
    c->port = port;
    pthread_mutex_unlock(&lock);
}

int pad_queue_contains(struct pad_client *q, const void *element)
{
    return of_pad(q, element) && q->wanted[pad_element_info(element)->cookie - 1];
}

const void *pad_queue_copy_next(struct pad_client *q)
{
    if (q->pad->input) hid_input_poll();
    pthread_mutex_lock(&lock);
    S32PadValue *v = take(q->values);
    pthread_mutex_unlock(&lock);
    return v;
}

/* Pads for tests, made of the descriptors of real ones */

static const uint8_t xbox_series[] = {
    0x05, 0x01, 0x09, 0x05, 0xa1, 0x01, 0x85, 0x01, 0x09, 0x01, 0xa1, 0x00, 0x09, 0x30, 0x09, 0x31, 0x15, 0x00, 0x27, 0xff,
    0xff, 0x00, 0x00, 0x95, 0x02, 0x75, 0x10, 0x81, 0x02, 0xc0, 0x09, 0x01, 0xa1, 0x00, 0x09, 0x32, 0x09, 0x35, 0x15, 0x00,
    0x27, 0xff, 0xff, 0x00, 0x00, 0x95, 0x02, 0x75, 0x10, 0x81, 0x02, 0xc0, 0x05, 0x02, 0x09, 0xc5, 0x15, 0x00, 0x26, 0xff,
    0x03, 0x95, 0x01, 0x75, 0x0a, 0x81, 0x02, 0x15, 0x00, 0x25, 0x00, 0x75, 0x06, 0x95, 0x01, 0x81, 0x03, 0x05, 0x02, 0x09,
    0xc4, 0x15, 0x00, 0x26, 0xff, 0x03, 0x95, 0x01, 0x75, 0x0a, 0x81, 0x02, 0x15, 0x00, 0x25, 0x00, 0x75, 0x06, 0x95, 0x01,
    0x81, 0x03, 0x05, 0x01, 0x09, 0x39, 0x15, 0x01, 0x25, 0x08, 0x35, 0x00, 0x46, 0x3b, 0x01, 0x66, 0x14, 0x00, 0x75, 0x04,
    0x95, 0x01, 0x81, 0x42, 0x75, 0x04, 0x95, 0x01, 0x15, 0x00, 0x25, 0x00, 0x35, 0x00, 0x45, 0x00, 0x65, 0x00, 0x81, 0x03,
    0x05, 0x09, 0x19, 0x01, 0x29, 0x0f, 0x15, 0x00, 0x25, 0x01, 0x75, 0x01, 0x95, 0x0f, 0x81, 0x02, 0x15, 0x00, 0x25, 0x00,
    0x75, 0x01, 0x95, 0x01, 0x81, 0x03, 0x05, 0x0c, 0x0a, 0xb2, 0x00, 0x15, 0x00, 0x25, 0x01, 0x95, 0x01, 0x75, 0x01, 0x81,
    0x02, 0x15, 0x00, 0x25, 0x00, 0x75, 0x07, 0x95, 0x01, 0x81, 0x03, 0x05, 0x0f, 0x09, 0x21, 0x85, 0x03, 0xa1, 0x02, 0x09,
    0x97, 0x15, 0x00, 0x25, 0x01, 0x75, 0x04, 0x95, 0x01, 0x91, 0x02, 0x15, 0x00, 0x25, 0x00, 0x75, 0x04, 0x95, 0x01, 0x91,
    0x03, 0x09, 0x70, 0x15, 0x00, 0x25, 0x64, 0x75, 0x08, 0x95, 0x04, 0x91, 0x02, 0x09, 0x50, 0x66, 0x01, 0x10, 0x55, 0x0e,
    0x15, 0x00, 0x26, 0xff, 0x00, 0x75, 0x08, 0x95, 0x01, 0x91, 0x02, 0x09, 0xa7, 0x15, 0x00, 0x26, 0xff, 0x00, 0x75, 0x08,
    0x95, 0x01, 0x91, 0x02, 0x65, 0x00, 0x55, 0x00, 0x09, 0x7c, 0x15, 0x00, 0x26, 0xff, 0x00, 0x75, 0x08, 0x95, 0x01, 0x91,
    0x02, 0xc0, 0xc0,
};

static const uint8_t dualsense[] = {
    0x05, 0x01, 0x09, 0x05, 0xa1, 0x01, 0x85, 0x01, 0x09, 0x30, 0x09, 0x31, 0x09, 0x32, 0x09, 0x35, 0x15, 0x00, 0x26, 0xff,
    0x00, 0x75, 0x08, 0x95, 0x04, 0x81, 0x02, 0x09, 0x39, 0x15, 0x00, 0x25, 0x07, 0x35, 0x00, 0x46, 0x3b, 0x01, 0x65, 0x14,
    0x75, 0x04, 0x95, 0x01, 0x81, 0x42, 0x65, 0x00, 0x05, 0x09, 0x19, 0x01, 0x29, 0x0e, 0x15, 0x00, 0x25, 0x01, 0x75, 0x01,
    0x95, 0x0e, 0x81, 0x02, 0x75, 0x06, 0x95, 0x01, 0x81, 0x01, 0x05, 0x01, 0x09, 0x33, 0x09, 0x34, 0x15, 0x00, 0x26, 0xff,
    0x00, 0x75, 0x08, 0x95, 0x02, 0x81, 0x02, 0x06, 0x00, 0xff, 0x15, 0x00, 0x26, 0xff, 0x00, 0x75, 0x08, 0x95, 0x4d, 0x85,
    0x31, 0x09, 0x31, 0x91, 0x02, 0x09, 0x3b, 0x81, 0x02, 0xc0,
};

static const uint8_t dualshock4[] = {
    0x05, 0x01, 0x09, 0x05, 0xa1, 0x01, 0x85, 0x01, 0x09, 0x30, 0x09, 0x31, 0x09, 0x32, 0x09, 0x35, 0x15, 0x00, 0x26, 0xff,
    0x00, 0x75, 0x08, 0x95, 0x04, 0x81, 0x02, 0x09, 0x39, 0x15, 0x00, 0x25, 0x07, 0x75, 0x04, 0x95, 0x01, 0x81, 0x42, 0x05,
    0x09, 0x19, 0x01, 0x29, 0x0e, 0x15, 0x00, 0x25, 0x01, 0x75, 0x01, 0x95, 0x0e, 0x81, 0x02, 0x75, 0x06, 0x95, 0x01, 0x81,
    0x01, 0x05, 0x01, 0x09, 0x33, 0x09, 0x34, 0x15, 0x00, 0x26, 0xff, 0x00, 0x75, 0x08, 0x95, 0x02, 0x81, 0x02, 0x06, 0x00,
    0xff, 0x09, 0x20, 0x15, 0x00, 0x26, 0xff, 0x00, 0x75, 0x08, 0x95, 0x4d, 0x85, 0x11, 0x81, 0x02, 0x09, 0x21, 0x91, 0x02,
    0xc0,
};

static const struct test_pad {
    const char *name;
    int vendor, product, version;
    const char *manufacturer, *title;
    const uint8_t *descriptor;
    size_t length;
} test_pads[] = {
    {"xbox", 0x045e, 0x0b13, 0x0509, "Microsoft", "Xbox Wireless Controller", xbox_series, sizeof(xbox_series)},
    {"dualsense", 0x054c, 0x0ce6, 0x0100, "Sony Interactive Entertainment", "DualSense Wireless Controller", dualsense, sizeof(dualsense)},
    {"dualshock4", 0x054c, 0x09cc, 0x0100, "Sony Computer Entertainment", "Wireless Controller", dualshock4, sizeof(dualshock4)},
    {"wired360", 0x045e, 0x028e, 0, "\u00a9Microsoft Corporation", "Controller", wired_360, sizeof(wired_360)},
};

static void add_test_pads(const char *names)
{
    char *list = strdup(names), *rest = list;
    for (const char *name; (name = strsep(&rest, ","));) {
        for (size_t k = 0; k < sizeof(test_pads) / sizeof(*test_pads); ++k) {
            const struct test_pad *t = &test_pads[k];
            if (strcmp(t->name, name)) continue;
            NSMutableDictionary *identity = [@{
                @kIOHIDTransportKey : t->version ? @"Bluetooth" : @"USB", @kIOHIDVendorIDKey : @(t->vendor), @kIOHIDProductIDKey : @(t->product),
                @kIOHIDManufacturerKey : @(t->manufacturer), @kIOHIDProductKey : @(t->title), @kIOHIDCountryCodeKey : @0,
                @kIOHIDLocationIDKey : @(0x53320000u + (uint32_t)pad_count)
            } mutableCopy];
            if (t->version) identity[@kIOHIDVersionNumberKey] = @(t->version);
            struct pad *p = new_pad(t->descriptor, t->length, identity, family_of(t->vendor, t->product));
            p->test = t;
            p->vendor = t->vendor;
            p->product = t->product;
            add_pad(p);
            [identity release];
        }
    }
    free(list);
}

static struct pad *test_pad_at(uint32_t index)
{
    struct pad *p = NULL;
    pthread_mutex_lock(&lock);
    for (int k = 0; k < pad_count && !p; ++k) {
        if (pads[k]->test && !index--) p = pads[k];
    }
    pthread_mutex_unlock(&lock);
    return p;
}

int pads_test_report(uint32_t index, const uint8_t *bytes, CFIndex length)
{
    pads_start();
    struct pad *p = test_pad_at(index);
    if (p) raw_report(p, bytes, length);
    return p != NULL;
}

int pads_test_connect(uint32_t index, int connected)
{
    pads_start();
    struct pad *p = test_pad_at(index);
    if (p) connect_pad(p, connected);
    return p != NULL;
}

static int hat_step(uint16_t buttons)
{
    for (int k = 0; k < 8; ++k) {
        if ((buttons & 15) == hat_buttons(k)) return k;
    }
    return 8;
}

static void send_pressed(struct pad *p)
{
    const struct pad_state *s = &p->pressed;
    uint32_t held = 0;
    int sony = family_of(p->test->vendor, p->test->product) == FAMILY_SONY;
    for (uint32_t k = 1; k < 16; ++k) {
        uint16_t button = button_named(sony ? FAMILY_SONY : FAMILY_XBOX, 0, k);
        if (button && (s->buttons & button)) held |= 1u << (k - 1);
    }
    const int16_t axes[4] = {s->lx, s->ly, s->rx, s->ry};
    uint8_t r[20] = {1};
    if (p->test->descriptor == wired_360) {
        NSData *report = new_wired_report(s);
        raw_report(p, [report bytes], (CFIndex)[report length]);
        [report release];
    } else if (sony) {
        for (int k = 0; k < 4; ++k) r[1 + k] = (uint8_t)((axes[k] + 32768) >> 8);
        uint32_t bits = (uint32_t)hat_step(s->buttons) | held << 4;
        for (int k = 0; k < 3; ++k) r[5 + k] = (uint8_t)(bits >> 8 * k);
        r[8] = s->lt;
        r[9] = s->rt;
        raw_report(p, r, 10);
    } else {
        for (int k = 0; k < 4; ++k) {
            uint16_t v = (uint16_t)(axes[k] + 32768);
            r[1 + 2 * k] = (uint8_t)v;
            r[2 + 2 * k] = (uint8_t)(v >> 8);
        }
        uint16_t pulls[2] = {(uint16_t)(s->lt * 1023 / 255), (uint16_t)(s->rt * 1023 / 255)};
        memcpy(r + 9, pulls, sizeof(pulls));
        r[13] = (uint8_t)((hat_step(s->buttons) + 1) % 9);
        r[14] = (uint8_t)held;
        r[15] = (uint8_t)(held >> 8);
        raw_report(p, r, 17);
    }
}

int pads_test_press(const char *what, double seconds)
{
    static const struct { const char *name; uint16_t button; } names[] = {
        {"a", A_BUTTON}, {"b", B_BUTTON}, {"x", X_BUTTON}, {"y", Y_BUTTON}, {"lb", LB}, {"rb", RB}, {"back", BACK}, {"start", START},
        {"guide", GUIDE}, {"ls", LS}, {"rs", RS}, {"up", UP}, {"down", DOWN}, {"left", LEFT}, {"right", RIGHT}};
    pads_start();
    struct pad *p = test_pad_at(0);
    if (!p) return 0;
    const char *value = strchr(what, '=');
    size_t length = value ? (size_t)(value - what) : strlen(what);
    double amount = value ? atof(value + 1) : 1;
    int16_t *axis = NULL;
    uint8_t *pull = NULL;
    uint16_t button = 0;
    if (length == 2 && !strncmp(what, "lx", 2)) axis = &p->pressed.lx;
    else if (length == 2 && !strncmp(what, "ly", 2)) axis = &p->pressed.ly;
    else if (length == 2 && !strncmp(what, "rx", 2)) axis = &p->pressed.rx;
    else if (length == 2 && !strncmp(what, "ry", 2)) axis = &p->pressed.ry;
    else if (length == 2 && !strncmp(what, "lt", 2)) pull = &p->pressed.lt;
    else if (length == 2 && !strncmp(what, "rt", 2)) pull = &p->pressed.rt;
    for (size_t k = 0; k < sizeof(names) / sizeof(*names); ++k) {
        if (strlen(names[k].name) == length && !strncmp(what, names[k].name, length)) button = names[k].button;
    }
    if (!axis && !pull && !button) return 0;
    if (axis) *axis = (int16_t)lround(fmin(fmax(amount, -1), 1) * 32767);
    else if (pull) *pull = (uint8_t)lround(fmin(fmax(amount, 0), 1) * 255);
    else p->pressed.buttons |= button;
    send_pressed(p);
    s32_main_turn_after(seconds, ^{
        if (axis) *axis = 0;
        else if (pull) *pull = 0;
        else p->pressed.buttons &= ~button;
        send_pressed(p);
    });
    return 1;
}

/* The pads connected to this Mac */

static const char family_key, hidden_key;
typedef id (^asked)(NSString *key);

static int host_number(IOHIDDeviceRef d, const char *key) { return [number(IOHIDDeviceGetProperty(d, (CFStringRef)@(key))) intValue]; }

static enum family family_by(asked ask)
{
    enum family f = family_of([number((CFTypeRef)ask(@kIOHIDVendorIDKey)) intValue], [number((CFTypeRef)ask(@kIOHIDProductIDKey)) intValue]);
    return f && [ask(@kIOHIDReportDescriptorKey) isKindOfClass:[NSData class]] ? f : FAMILY_OTHER;
}

/* Asking IOKit for the elements of a mouse or keyboard brings up macOS's question about the Input Monitoring permission, which
   the programs here do not need: theirs are the runtime's. So a device is judged by its properties alone. */
static int guarded_by(asked ask)
{
    int typing = [ask(@"RequiresTCCAuthorization") isEqual:@YES], playing = 0;
    id pairs = ask(@kIOHIDDeviceUsagePairsKey);
    for (NSDictionary *pair in [pairs isKindOfClass:[NSArray class]] ? pairs : nil) {
        if (![pair isKindOfClass:[NSDictionary class]] || [pair[@kIOHIDDeviceUsagePageKey] intValue] != kHIDPage_GenericDesktop) continue;
        int usage = [pair[@kIOHIDDeviceUsageKey] intValue];
        typing |= usage == kHIDUsage_GD_Mouse || usage == kHIDUsage_GD_Keyboard || usage == kHIDUsage_GD_Keypad;
        playing |= usage == kHIDUsage_GD_Joystick || usage == kHIDUsage_GD_GamePad || usage == kHIDUsage_GD_MultiAxisController;
    }
    return typing && (!playing || iokit_refuses_devices());
}

/* The sensors inside newer Macs. Their usages are numbered like game pads on another page, which some programs do not look at. */
static int sensor_by(asked ask)
{
    id page = ask(@kIOHIDPrimaryUsagePageKey), transport = ask(@kIOHIDTransportKey);
    int of = [number((CFTypeRef)page) intValue];
    if (of != kHIDPage_Sensor && of < kHIDPage_VendorDefinedStart) return 0;
    return [transport isKindOfClass:[NSString class]] && ![transport hasPrefix:@"USB"] && ![transport hasPrefix:@"Bluetooth"];
}

/* Some games take a trigger that rests at the end of its axis for a pressed one. Then the pads after it can set no button in them. */
static void tell_of_unchanged(asked ask)
{
    static pthread_mutex_t telling = PTHREAD_MUTEX_INITIALIZER;
    static uint64_t told[16];
    static size_t count;
    int (^n)(const char *) = ^(const char *key) { return [number((CFTypeRef)ask(@(key))) intValue]; };
    int usage = n(kIOHIDPrimaryUsageKey), vendor = n(kIOHIDVendorIDKey), product = n(kIOHIDProductIDKey);
    if (n(kIOHIDPrimaryUsagePageKey) != kHIDPage_GenericDesktop ||
        (usage != kHIDUsage_GD_Joystick && usage != kHIDUsage_GD_GamePad && usage != kHIDUsage_GD_MultiAxisController))
        return;
    uint64_t which = (uint64_t)(uint16_t)vendor << 48 | (uint64_t)(uint16_t)product << 32 | (uint32_t)n(kIOHIDLocationIDKey);
    pthread_mutex_lock(&telling);
    size_t k = 0;
    while (k < count && told[k] != which) ++k;
    int new = k == count && count < sizeof(told) / sizeof(*told);
    if (new) told[count++] = which;
    pthread_mutex_unlock(&telling);
    if (new) s32_note("hid: the game pad %04x:%04x is shown to the program as it is", vendor, product);
}

static int remembered(IOHIDDeviceRef d, const void *key, int (^find)(asked))
{
    NSNumber *known = objc_getAssociatedObject((id)d, key);
    if (!known) {
        known = @(find(^(NSString *name) { return (id)IOHIDDeviceGetProperty(d, (CFStringRef)name); }));
        objc_setAssociatedObject((id)d, key, known, OBJC_ASSOCIATION_RETAIN);
    }
    return [known intValue];
}

static enum family host_family(IOHIDDeviceRef d)
{
    return (enum family)remembered(d, &family_key, ^(asked ask) { return (int)family_by(ask); });
}

static int translates(void) { return translating() && !iokit_refuses_devices(); }

int pads_hide(IOHIDDeviceRef d)
{
    return pads_replace(d) || remembered(d, &hidden_key, ^(asked ask) {
        int hidden = guarded_by(ask) || sensor_by(ask);
        if (!hidden) tell_of_unchanged(ask);
        return hidden;
    });
}

static int service_is(io_service_t service, int (^kind)(asked))
{
    if (!IOObjectConformsTo(service, kIOHIDDeviceKey)) return 0;
    @autoreleasepool {
        return kind(^(NSString *name) { return [(id)IORegistryEntryCreateCFProperty(service, (CFStringRef)name, NULL, 0) autorelease]; });
    }
}

static int replaced_by(asked ask) { return guarded_by(ask) || (translates() && family_by(ask) != FAMILY_OTHER); }

int pads_hide_service(io_service_t service)
{
    return service_is(service, ^(asked ask) {
        int hidden = replaced_by(ask) || sensor_by(ask);
        if (!hidden) tell_of_unchanged(ask);
        return hidden;
    });
}

/* A program that goes through the whole registry finds the Mac's devices there too. */
struct pad *pads_in_place_of(io_service_t service)
{
    if (iokit_made(service)) return iokit_device_pad(service);
    if (!service_is(service, ^(asked ask) { return replaced_by(ask); })) return NULL;
    struct pad *found = NULL;
    pthread_mutex_lock(&lock);
    for (int k = 0; k < pad_count && !found; ++k) {
        if (pads[k]->host && !pads[k]->gone && IOObjectIsEqualTo(IOHIDDeviceGetService(pads[k]->host), service)) found = pads[k];
    }
    pthread_mutex_unlock(&lock);
    return found ? found : hid_input_in_place_of(service);
}

static void host_report(void *context, IOReturn result, void *sender, IOHIDReportType type, uint32_t report, uint8_t *bytes, CFIndex length)
{
    @autoreleasepool {
        if (result == kIOReturnSuccess && type == kIOHIDReportTypeInput) raw_report(context, bytes, length);
    }
}

static void show_host_pad(IOHIDDeviceRef d)
{
    enum family family = host_family(d);
    if (!family) return;
    struct pad *p = NULL;
    uint32_t location = (uint32_t)host_number(d, kIOHIDLocationIDKey);
    CFTypeRef serial = IOHIDDeviceGetProperty(d, CFSTR(kIOHIDSerialNumberKey));
    for (int k = 0; k < pad_count && !p; ++k) {
        IOHIDDeviceRef old = pads[k]->host;
        if (!old) continue;
        if (old == d) return;
        CFTypeRef before = IOHIDDeviceGetProperty(old, CFSTR(kIOHIDSerialNumberKey));
        if (pads[k]->gone && serial && before && CFEqual(serial, before)) p = pads[k];
    }
    int again = p != NULL;
    if (!again) {
        if (pad_count == MOST_PADS) return;
        NSData *descriptor = (NSData *)IOHIDDeviceGetProperty(d, CFSTR(kIOHIDReportDescriptorKey));
        p = new_pad([descriptor bytes], [descriptor length], @{ @kIOHIDLocationIDKey : @(location) }, family);
    }
    IOHIDDeviceRef old = p->host;
    p->host = (IOHIDDeviceRef)CFRetain(d);
    p->vendor = host_number(d, kIOHIDVendorIDKey);
    p->product = host_number(d, kIOHIDProductIDKey);
    if (old) CFRelease(old);
    IOHIDDeviceRegisterInputReportCallback(d, p->host_report, sizeof(p->host_report), host_report, p);
    if (again) connect_pad(p, 1);
    else add_pad(p);
    s32_warn("hid: the game pad %04x:%04x is shown to the program as a wired Xbox 360 controller (S32_PADS=real shows it as it is)",
             p->vendor, p->product);
}

static void not_opened(IOReturn result)
{
    s32_warn("hid: macOS did not let the runtime open a game pad (0x%08x): its buttons will do nothing. Another program may hold it", (unsigned)result);
}

static void host_found(void *context, IOReturn result, void *sender, IOHIDDeviceRef d)
{
    @autoreleasepool {
        if (result != kIOReturnSuccess && host_family(d)) not_opened(result);
        show_host_pad(d);
    }
}

static void host_lost(void *context, IOReturn result, void *sender, IOHIDDeviceRef d)
{
    @autoreleasepool {
        for (int k = 0; k < pad_count; ++k) {
            if (pads[k]->host != d) continue;
            s32_note("hid: the game pad %04x:%04x went away", pads[k]->vendor, pads[k]->product);
            connect_pad(pads[k], 0);
        }
    }
}

static void *host_pads(void *manager)
{
    pthread_setname_np("32silicon pads");
    IOHIDManagerRegisterDeviceMatchingCallback(manager, host_found, NULL);
    IOHIDManagerRegisterDeviceRemovalCallback(manager, host_lost, NULL);
    IOHIDManagerScheduleWithRunLoop(manager, CFRunLoopGetCurrent(), kCFRunLoopDefaultMode);
    IOReturn result = IOHIDManagerOpen(manager, kIOHIDOptionsTypeNone);
    if (result != kIOReturnSuccess && pad_count) not_opened(result);
    for (;;) CFRunLoopRunInMode(kCFRunLoopDefaultMode, 1e9, false);
    return NULL;
}

struct pad *pads_add(const uint8_t *descriptor, size_t length, CFDictionaryRef identity)
{
    struct pad *p = new_pad(descriptor, length, (NSDictionary *)identity, FAMILY_OTHER);
    p->input = 1;
    add_pad(p);
    return p;
}

void pads_report(struct pad *p, const uint8_t *report, CFIndex length) { report_came(p, report, length); }

int pads_listeners(struct pad *p)
{
    int n = 0;
    pthread_mutex_lock(&lock);
    for (struct pad_client *c = clients; c; c = c->next) n += listens(c, p, PAD_VALUE);
    pthread_mutex_unlock(&lock);
    return n;
}

const void *pad_create_device(struct pad *p)
{
    pthread_mutex_lock(&lock);
    S32PadDevice *d = new_device(p);
    pthread_mutex_unlock(&lock);
    return d;
}

uint32_t pad_service(const void *device)
{
    pthread_mutex_lock(&lock);
    uint32_t service = ((S32PadDevice *)device)->service;
    pthread_mutex_unlock(&lock);
    return service;
}

int pad_is_open(const void *device) { return ((S32PadDevice *)device)->client->open; }

int pad_matches(struct pad *p, CFDictionaryRef match) { return device_matches(p, (NSDictionary *)match); }

static void find_pads(void)
{
    @autoreleasepool {
        hid_input_start();
        const char *tests = getenv("S32_TEST_PADS");
        if (tests) add_test_pads(tests);
        if (iokit_refuses_devices() || !translating()) return;
        IOHIDManagerRef manager = IOHIDManagerCreate(NULL, kIOHIDOptionsTypeNone);
        IOHIDManagerSetDeviceMatchingMultiple(manager, (CFArrayRef)@[
            @{ @kIOHIDDeviceUsagePageKey : @(kHIDPage_GenericDesktop), @kIOHIDDeviceUsageKey : @(kHIDUsage_GD_GamePad), @kIOHIDVendorIDKey : @0x045e },
            @{ @kIOHIDDeviceUsagePageKey : @(kHIDPage_GenericDesktop), @kIOHIDDeviceUsageKey : @(kHIDUsage_GD_GamePad), @kIOHIDVendorIDKey : @0x054c },
        ]);
        NSSet *now = (NSSet *)IOHIDManagerCopyDevices(manager);
        for (id d in now) show_host_pad((IOHIDDeviceRef)d);
        [now release];
        pthread_t thread;
        if (!pthread_create(&thread, NULL, host_pads, manager)) pthread_detach(thread);
    }
}

void pads_start(void)
{
    static pthread_once_t once = PTHREAD_ONCE_INIT;
    pthread_once(&once, find_pads);
}

int pads_replace(IOHIDDeviceRef device)
{
    return translates() && host_family(device) != FAMILY_OTHER;
}

/* A program that seizes a pad would also take it from the runtime, which reads it for the program. */
IOOptionBits pads_open_options(IOHIDDeviceRef device, IOOptionBits options)
{
    return pads_replace(device) ? options & ~(IOOptionBits)kIOHIDOptionsTypeSeizeDevice : options;
}
