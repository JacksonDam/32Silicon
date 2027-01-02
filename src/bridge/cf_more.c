#include "cf.h"
#include "cfm.h"
#include "panels.h"
#include "window.h"
#include "../log.h"
#include "../record.h"

#include <CoreFoundation/CFPlugInCOM.h>
#include <dispatch/dispatch.h>
#include <pthread.h>
#include <stdlib.h>

#pragma clang diagnostic ignored "-Wdeprecated-declarations"

#define W(v) ((uint32_t)(uintptr_t)(v))
#define P(w) ((void *)(uintptr_t)(uint32_t)(w))
#define ALLOC(i) cf_allocator_in(A(c, i))

enum { CF_COPY_XML_INFO = 0x200u, CF_COPY_XML_ATTRIBUTES = 0x201u };
enum { MAX_COMPONENTS = 16 };

static void *obj(struct gcall *c, unsigned i)
{
    const void *o = CFA(c, i);
    if (!o && A(c, i)) s32_warn("%s: argument %u (0x%08x) is not a CoreFoundation object", bridge_current_name(c), i, A(c, i));
    return (void *)(uintptr_t)o;
}

static double arg_double(struct gcall *c, unsigned i) { return AD(c, i); }

static int component_count(const char *desc)
{
    size_t n = desc ? strlen(desc) : 0;
    return n <= MAX_COMPONENTS ? (int)n : -1;
}

BRIDGE(b_CFCalendarComposeAbsoluteTime)
{
    CFCalendarRef cal = obj(c, 0);
    const char *desc = AS(c, 2);
    int n = component_count(desc);
    if (!cal || !A(c, 1) || n < 0) {
        RBOOL(c, 0);
        return;
    }
    int v[MAX_COMPONENTS] = {0};
    for (int k = 0; k < n; ++k) v[k] = (int32_t)A(c, 3 + (unsigned)k);
    CFAbsoluteTime at;
    memcpy(&at, g2h(A(c, 1)), 8);
    Boolean ok = CFCalendarComposeAbsoluteTime(cal, &at, desc, v[0], v[1], v[2], v[3], v[4], v[5], v[6], v[7], v[8], v[9],
                                               v[10], v[11], v[12], v[13], v[14], v[15]);
    if (ok) memcpy(g2h(A(c, 1)), &at, 8);
    RBOOL(c, ok);
}

static void out_ints(struct gcall *c, unsigned first, int n, int **p, int *scratch)
{
    for (int k = 0; k < MAX_COMPONENTS; ++k) {
        uint32_t a = k < n ? A(c, first + (unsigned)k) : 0;
        p[k] = a ? (int *)g2h(a) : &scratch[k];
    }
}

BRIDGE(b_CFCalendarDecomposeAbsoluteTime)
{
    CFCalendarRef cal = obj(c, 0);
    const char *desc = AS(c, 3);
    int n = component_count(desc);
    if (!cal || n < 0) {
        RBOOL(c, 0);
        return;
    }
    int *p[MAX_COMPONENTS], scratch[MAX_COMPONENTS];
    out_ints(c, 4, n, p, scratch);
    RBOOL(c, CFCalendarDecomposeAbsoluteTime(cal, arg_double(c, 1), desc, p[0], p[1], p[2], p[3], p[4], p[5], p[6], p[7],
                                             p[8], p[9], p[10], p[11], p[12], p[13], p[14], p[15]));
}

BRIDGE(b_CFCalendarAddComponents)
{
    CFCalendarRef cal = obj(c, 0);
    const char *desc = AS(c, 3);
    int n = component_count(desc);
    if (!cal || !A(c, 1) || n < 0) {
        RBOOL(c, 0);
        return;
    }
    int v[MAX_COMPONENTS] = {0};
    for (int k = 0; k < n; ++k) v[k] = (int32_t)A(c, 4 + (unsigned)k);
    CFAbsoluteTime at;
    memcpy(&at, g2h(A(c, 1)), 8);
    Boolean ok = CFCalendarAddComponents(cal, &at, A(c, 2), desc, v[0], v[1], v[2], v[3], v[4], v[5], v[6], v[7], v[8],
                                         v[9], v[10], v[11], v[12], v[13], v[14], v[15]);
    if (ok) memcpy(g2h(A(c, 1)), &at, 8);
    RBOOL(c, ok);
}

BRIDGE(b_CFCalendarGetComponentDifference)
{
    CFCalendarRef cal = obj(c, 0);
    const char *desc = AS(c, 6);
    int n = component_count(desc);
    if (!cal || n < 0) {
        RBOOL(c, 0);
        return;
    }
    int *p[MAX_COMPONENTS], scratch[MAX_COMPONENTS];
    out_ints(c, 7, n, p, scratch);
    RBOOL(c, CFCalendarGetComponentDifference(cal, arg_double(c, 1), arg_double(c, 3), A(c, 5), desc, p[0], p[1], p[2],
                                              p[3], p[4], p[5], p[6], p[7], p[8], p[9], p[10], p[11], p[12], p[13],
                                              p[14], p[15]));
}

BRIDGE(b_CFTreeGetChildren)
{
    CFTreeRef tree = obj(c, 0);
    if (!tree || !A(c, 1)) return;
    CFIndex n = CFTreeGetChildCount(tree);
    if (n <= 0) return;
    CFTreeRef *children = calloc((size_t)n, sizeof(*children));
    CFTreeGetChildren(tree, children);
    for (CFIndex k = 0; k < n; ++k) gw32(A(c, 1) + 4 * (uint32_t)k, s32_cf_to_guest(children[k]));
    free(children);
}

struct guest_fn {
    uint32_t function;
    uint32_t context;
};

static void tree_applier(const void *value, void *context)
{
    struct guest_fn *f = context;
    const uint32_t args[] = {s32_cf_to_guest(value), f->context};
    cpu_call(f->function, args, 2);
}

static CFComparisonResult tree_comparator(const void *x, const void *y, void *context)
{
    struct guest_fn *f = context;
    const uint32_t args[] = {s32_cf_to_guest(x), s32_cf_to_guest(y), f->context};
    return (int32_t)(uint32_t)cpu_call(f->function, args, 3);
}

BRIDGE(b_CFTreeApplyFunctionToChildren)
{
    CFTreeRef tree = obj(c, 0);
    if (!tree || !A(c, 1)) return;
    struct guest_fn f = {A(c, 1), A(c, 2)};
    CFTreeApplyFunctionToChildren(tree, tree_applier, &f);
}

BRIDGE(b_CFTreeSortChildren)
{
    CFTreeRef tree = obj(c, 0);
    if (!tree || !A(c, 1)) return;
    struct guest_fn f = {A(c, 1), A(c, 2)};
    CFTreeSortChildren(tree, tree_comparator, &f);
}

BRIDGE(b_CFStringTokenizerGetCurrentSubTokens)
{
    CFStringTokenizerRef t = obj(c, 0);
    int32_t max = (int32_t)A(c, 2);
    if (!t) {
        R32(c, 0);
        return;
    }
    CFRange *ranges = max > 0 && A(c, 1) ? calloc((size_t)max, sizeof(*ranges)) : NULL;
    CFIndex n = CFStringTokenizerGetCurrentSubTokens(t, ranges, ranges ? max : 0, obj(c, 3));
    for (CFIndex k = 0; ranges && k < n && k < max; ++k) gw_range(A(c, 1) + 8 * (uint32_t)k, ranges[k]);
    free(ranges);
    R32(c, cf_clamp_index(n));
}

enum { FACTORY_SLOTS = 32 };

static uint32_t factories[FACTORY_SLOTS];
static pthread_mutex_t plugin_lock = PTHREAD_MUTEX_INITIALIZER;
static __thread int factory_answered;

static void *call_factory(int slot, CFAllocatorRef allocator, CFUUIDRef type)
{
    const uint32_t args[] = {cf_allocator_out(allocator), s32_cf_to_guest(type)};
    uint32_t result = (uint32_t)cpu_call(factories[slot], args, 2);
    factory_answered = 1;
    return P(result);
}

#define FACTORY_LIST(X) \
    X(0) X(1) X(2) X(3) X(4) X(5) X(6) X(7) X(8) X(9) X(10) X(11) X(12) X(13) X(14) X(15) \
    X(16) X(17) X(18) X(19) X(20) X(21) X(22) X(23) X(24) X(25) X(26) X(27) X(28) X(29) X(30) X(31)
#define FACTORY_FN(n) \
    static void *factory_##n(CFAllocatorRef a, CFUUIDRef t) { return call_factory(n, a, t); }
FACTORY_LIST(FACTORY_FN)
#define FACTORY_ENTRY(n) factory_##n,
static CFPlugInFactoryFunction const factory_trampolines[FACTORY_SLOTS] = {FACTORY_LIST(FACTORY_ENTRY)};

BRIDGE(b_CFPlugInRegisterFactoryFunction)
{
    CFUUIDRef factory = obj(c, 0);
    uint32_t function = A(c, 1);
    if (!factory || !function) {
        RBOOL(c, 0);
        return;
    }
    int slot = -1;
    pthread_mutex_lock(&plugin_lock);
    for (int k = 0; k < FACTORY_SLOTS && slot < 0; ++k)
        if (factories[k] == function) slot = k;
    for (int k = 0; k < FACTORY_SLOTS && slot < 0; ++k)
        if (!factories[k]) {
            factories[k] = function;
            slot = k;
        }
    pthread_mutex_unlock(&plugin_lock);
    if (slot < 0) {
        s32_warn("CFPlugInRegisterFactoryFunction: more than %d guest factory functions", FACTORY_SLOTS);
        RBOOL(c, 0);
        return;
    }
    RBOOL(c, CFPlugInRegisterFactoryFunction(factory, factory_trampolines[slot]));
}

static uint32_t bundle_factory(CFUUIDRef factory)
{
    CFStringRef id = CFUUIDCreateString(NULL, factory);
    CFArrayRef bundles = CFBundleGetAllBundles();
    uint32_t function = 0;
    for (CFIndex k = 0; bundles && !function && k < CFArrayGetCount(bundles); ++k) {
        CFBundleRef bundle = (CFBundleRef)CFArrayGetValueAtIndex(bundles, k);
        CFTypeRef table = CFBundleGetValueForInfoDictionaryKey(bundle, CFSTR("CFPlugInFactories"));
        if (!table || CFGetTypeID(table) != CFDictionaryGetTypeID()) continue;
        CFStringRef name = NULL;
        CFIndex n = CFDictionaryGetCount(table);
        const void **keys = calloc((size_t)(n > 0 ? n : 1), sizeof(*keys));
        const void **values = calloc((size_t)(n > 0 ? n : 1), sizeof(*values));
        CFDictionaryGetKeysAndValues(table, keys, values);
        for (CFIndex j = 0; j < n && !name; ++j)
            if (CFGetTypeID(keys[j]) == CFStringGetTypeID() &&
                CFStringCompare(keys[j], id, kCFCompareCaseInsensitive) == kCFCompareEqualTo &&
                CFGetTypeID(values[j]) == CFStringGetTypeID())
                name = values[j];
        free(keys);
        free(values);
        if (!name) continue;
        uint32_t lookup = bridge_lookup("_CFBundleGetFunctionPointerForName");
        if (!lookup) break;
        const uint32_t args[] = {s32_cf_to_guest(bundle), s32_cf_to_guest(name)};
        function = (uint32_t)cpu_call(lookup, args, 2);
    }
    CFRelease(id);
    return function;
}

BRIDGE(b_CFPlugInInstanceCreate)
{
    CFUUIDRef factory = obj(c, 1), type = obj(c, 2);
    if (!factory || !type) {
        R32(c, 0);
        return;
    }
    factory_answered = 0;
    void *instance = CFPlugInInstanceCreate(ALLOC(0), factory, type);
    if (factory_answered) {
        factory_answered = 0;
        R32(c, W(instance));
        return;
    }
    if (instance) {
        IUnknownVTbl **unknown = instance;
        (*unknown)->Release(instance);
    }
    uint32_t function = bundle_factory(factory);
    if (!function) {
        R32(c, 0);
        return;
    }
    const uint32_t args[] = {A(c, 0), A(c, 2)};
    R32(c, (uint32_t)cpu_call(function, args, 2));
}

struct instance_data {
    uint32_t data;
    uint32_t deallocate;
    uint32_t get_interface;
};

static struct instance_data *instance_of(CFPlugInInstanceRef instance)
{
    return instance ? CFPlugInInstanceGetInstanceData(instance) : NULL;
}

static void instance_deallocate(void *data)
{
    struct instance_data *d = data;
    if (d->deallocate) {
        const uint32_t args[] = {d->data};
        cpu_call(d->deallocate, args, 1);
    }
    gfree(d->data);
}

static Boolean instance_interface(CFPlugInInstanceRef instance, CFStringRef name, void **ftbl)
{
    struct instance_data *d = instance_of(instance);
    if (!d || !d->get_interface) return false;
    uint32_t out = gcalloc(1, 4);
    const uint32_t args[] = {s32_cf_to_guest(instance), s32_cf_to_guest(name), out};
    Boolean ok = (cpu_call(d->get_interface, args, 3) & 0xff) != 0;
    if (ftbl) *ftbl = P(gr32(out));
    gfree(out);
    return ok;
}

BRIDGE(b_CFPlugInInstanceCreateWithInstanceDataSize)
{
    int32_t size = (int32_t)A(c, 1);
    if (size < 0) size = 0;
    uint32_t data = gcalloc(1, (size_t)size ? (size_t)size : 1);
    if (!data) {
        R32(c, 0);
        return;
    }
    CFPlugInInstanceRef instance = CFPlugInInstanceCreateWithInstanceDataSize(ALLOC(0), sizeof(struct instance_data),
                                                                             instance_deallocate, obj(c, 3),
                                                                             instance_interface);
    struct instance_data *d = instance_of(instance);
    if (!d) {
        gfree(data);
        R32(c, 0);
        return;
    }
    *d = (struct instance_data){data, A(c, 2), A(c, 4)};
    RGIVE(c, instance);
}

BRIDGE(b_CFPlugInInstanceGetInstanceData)
{
    struct instance_data *d = instance_of(obj(c, 0));
    R32(c, d ? d->data : 0);
}

BRIDGE(b_CFPlugInInstanceGetInterfaceFunctionTable)
{
    CFPlugInInstanceRef instance = obj(c, 0);
    void *ftbl = NULL;
    Boolean ok = instance && CFPlugInInstanceGetInterfaceFunctionTable(instance, obj(c, 1), &ftbl);
    if (A(c, 2)) gw32(A(c, 2), ok ? W(ftbl) : 0);
    RBOOL(c, ok);
}

struct layout {
    char code;
    uint16_t guest, host;
};

static size_t plan(const char *codes, struct layout *out, size_t *guest_size)
{
    size_t g = 0, h = 0, n = 0, halign = 1;
    for (const char *p = codes; *p; ++p, ++n) {
        size_t gs = *p == 'b' ? 1 : 4, hs = *p == 'o' || *p == 'l' ? 8 : *p == 'b' ? 1 : 4;
        g = (g + gs - 1) & ~(gs - 1);
        h = (h + hs - 1) & ~(hs - 1);
        if (hs > halign) halign = hs;
        out[n] = (struct layout){*p, (uint16_t)g, (uint16_t)h};
        g += gs;
        h += hs;
    }
    *guest_size = (g + 3) & ~(size_t)3;
    return (h + halign - 1) & ~(halign - 1);
}

static void fields_in(const char *codes, uint32_t guest, uint8_t *host)
{
    struct layout f[8];
    size_t gsize;
    plan(codes, f, &gsize);
    for (size_t k = 0; codes[k]; ++k) {
        uint8_t *h = host + f[k].host;
        uint32_t g = guest + f[k].guest;
        if (f[k].code == 'o') {
            const void *o = s32_cf_from_guest(gr32(g));
            memcpy(h, &o, sizeof(o));
        } else if (f[k].code == 'l') {
            intptr_t v = (int32_t)gr32(g);
            memcpy(h, &v, sizeof(v));
        } else if (f[k].code == 'u') {
            uint32_t v = gr32(g);
            memcpy(h, &v, 4);
        } else {
            *h = gr8(g);
        }
    }
}

static void fields_out(const char *codes, const uint8_t *host, uint8_t *guest)
{
    struct layout f[8];
    size_t gsize;
    plan(codes, f, &gsize);
    for (size_t k = 0; codes[k]; ++k) {
        const uint8_t *h = host + f[k].host;
        uint8_t *g = guest + f[k].guest;
        uint32_t v;
        if (f[k].code == 'o') {
            const void *o;
            memcpy(&o, h, sizeof(o));
            v = s32_cf_to_guest(o);
        } else if (f[k].code == 'l') {
            intptr_t x;
            memcpy(&x, h, sizeof(x));
            v = (uint32_t)(int32_t)x;
        } else if (f[k].code == 'u') {
            memcpy(&v, h, 4);
        } else {
            *g = *h;
            continue;
        }
        memcpy(g, &v, 4);
    }
}

static const char *xml_info_codes(CFIndex type)
{
    switch (type) {
    case kCFXMLNodeTypeDocument: return "ou";
    case kCFXMLNodeTypeElement: return "oob";
    case kCFXMLNodeTypeProcessingInstruction: return "o";
    case kCFXMLNodeTypeEntity: return "loooo";
    case kCFXMLNodeTypeEntityReference: return "l";
    case kCFXMLNodeTypeDocumentType: return "oo";
    case kCFXMLNodeTypeNotation: return "oo";
    case kCFXMLNodeTypeElementTypeDeclaration: return "o";
    case kCFXMLNodeTypeAttributeListDeclaration: return "l*";
    }
    return NULL;
}

BRIDGE(b_CFXMLNodeCreate)
{
    CFIndex type = (int32_t)A(c, 1);
    const char *codes = xml_info_codes(type);
    uint32_t info = A(c, 3);
    uint8_t host[64] = {0};
    void *attributes = NULL;
    const void *pointer = NULL;
    if (codes && info) {
        if (codes[1] == '*') {
            int32_t n = (int32_t)gr32(info);
            uint32_t list = gr32(info + 4);
            CFXMLAttributeListDeclarationInfo *a = (CFXMLAttributeListDeclarationInfo *)host;
            a->numberOfAttributes = n > 0 ? n : 0;
            if (n > 0 && list) {
                attributes = calloc((size_t)n, sizeof(CFXMLAttributeDeclarationInfo));
                for (int32_t k = 0; k < n; ++k)
                    fields_in("ooo", list + 12 * (uint32_t)k, (uint8_t *)attributes + sizeof(CFXMLAttributeDeclarationInfo) * (size_t)k);
            }
            a->attributes = attributes;
        } else {
            fields_in(codes, info, host);
        }
        pointer = host;
    }
    CFXMLNodeRef node = CFXMLNodeCreate(ALLOC(0), type, obj(c, 2), pointer, (int32_t)A(c, 4));
    free(attributes);
    RGIVE(c, node);
}

BRIDGE(b_CFXMLNodeGetInfoPtr)
{
    CFXMLNodeRef node = obj(c, 0);
    const void *info = node ? CFXMLNodeGetInfoPtr(node) : NULL;
    const char *codes = info ? xml_info_codes(CFXMLNodeGetTypeCode(node)) : NULL;
    if (!codes) {
        R32(c, 0);
        return;
    }
    uint8_t guest[64] = {0};
    size_t size = 0;
    if (codes[1] == '*') {
        const CFXMLAttributeListDeclarationInfo *a = info;
        CFIndex n = a->numberOfAttributes > 0 && a->attributes ? a->numberOfAttributes : 0;
        uint32_t list = 0;
        if (n > 0) {
            uint8_t *bytes = calloc((size_t)n, 12);
            for (CFIndex k = 0; k < n; ++k) fields_out("ooo", (const uint8_t *)&a->attributes[k], bytes + 12 * k);
            list = cf_guest_copy(node, CF_COPY_XML_ATTRIBUTES, bytes, (uint32_t)(12 * n));
            free(bytes);
        }
        uint32_t words[2] = {cf_clamp_index(a->numberOfAttributes), list};
        memcpy(guest, words, 8);
        size = 8;
    } else {
        struct layout f[8];
        plan(codes, f, &size);
        fields_out(codes, info, guest);
    }
    R32(c, cf_guest_copy(node, CF_COPY_XML_INFO, guest, (uint32_t)size));
}

struct parser {
    uint32_t callbacks[6];
    uint32_t context[5];
    int references;
};

static const void *parser_retain(const void *info)
{
    struct parser *p = (struct parser *)info;
    __atomic_add_fetch(&p->references, 1, __ATOMIC_ACQ_REL);
    return info;
}

static void parser_release(const void *info)
{
    struct parser *p = (struct parser *)info;
    if (__atomic_sub_fetch(&p->references, 1, __ATOMIC_ACQ_REL) > 0) return;
    if (p->context[3]) {
        const uint32_t args[] = {p->context[1]};
        cpu_call(p->context[3], args, 1);
    }
    free(p);
}

static CFStringRef parser_describe(const void *info)
{
    const struct parser *p = info;
    if (!p->context[4]) return CFStringCreateWithFormat(NULL, NULL, CFSTR("<0x%08x>"), p->context[1]);
    const uint32_t args[] = {p->context[1]};
    return s32_cf_from_guest((uint32_t)cpu_call(p->context[4], args, 1));
}

static void *parser_create(CFXMLParserRef parser, CFXMLNodeRef node, void *info)
{
    struct parser *p = info;
    const uint32_t args[] = {s32_cf_to_guest(parser), s32_cf_to_guest(node), p->context[1]};
    return P(cpu_call(p->callbacks[1], args, 3));
}

static void parser_add_child(CFXMLParserRef parser, void *parent, void *child, void *info)
{
    struct parser *p = info;
    const uint32_t args[] = {s32_cf_to_guest(parser), W(parent), W(child), p->context[1]};
    cpu_call(p->callbacks[2], args, 4);
}

static void parser_end(CFXMLParserRef parser, void *structure, void *info)
{
    struct parser *p = info;
    const uint32_t args[] = {s32_cf_to_guest(parser), W(structure), p->context[1]};
    cpu_call(p->callbacks[3], args, 3);
}

static CFDataRef parser_resolve(CFXMLParserRef parser, CFXMLExternalID *id, void *info)
{
    struct parser *p = info;
    uint32_t g = gcalloc(1, 8);
    if (id) {
        gw32(g, s32_cf_to_guest(id->systemID));
        gw32(g + 4, s32_cf_to_guest(id->publicID));
    }
    const uint32_t args[] = {s32_cf_to_guest(parser), id ? g : 0, p->context[1]};
    CFDataRef data = s32_cf_from_guest((uint32_t)cpu_call(p->callbacks[4], args, 3));
    gfree(g);
    return data;
}

static Boolean parser_error(CFXMLParserRef parser, CFXMLParserStatusCode error, void *info)
{
    struct parser *p = info;
    const uint32_t args[] = {s32_cf_to_guest(parser), (uint32_t)(int32_t)error, p->context[1]};
    return (cpu_call(p->callbacks[5], args, 3) & 0xff) != 0;
}

static struct parser *parser_of(CFXMLParserRef parser)
{
    if (!parser) return NULL;
    CFXMLParserContext context = {0};
    CFXMLParserGetContext(parser, &context);
    return context.retain == parser_retain ? context.info : NULL;
}

static CFXMLParserRef make_parser(struct gcall *c, CFDataRef data, CFURLRef url, uint32_t options, uint32_t version,
                                  uint32_t callbacks, uint32_t context)
{
    struct parser *p = calloc(1, sizeof(*p));
    if (callbacks)
        for (int k = 0; k < 6; ++k) p->callbacks[k] = gr32(callbacks + 4 * (uint32_t)k);
    if (context)
        for (int k = 0; k < 5; ++k) p->context[k] = gr32(context + 4 * (uint32_t)k);
    if (p->context[2]) {
        const uint32_t args[] = {p->context[1]};
        p->context[1] = (uint32_t)cpu_call(p->context[2], args, 1);
    }
    p->references = 1;
    CFXMLParserCallBacks cb = {0, p->callbacks[1] ? parser_create : NULL, p->callbacks[2] ? parser_add_child : NULL,
                               p->callbacks[3] ? parser_end : NULL, p->callbacks[4] ? parser_resolve : NULL,
                               p->callbacks[5] ? parser_error : NULL};
    CFXMLParserContext cx = {0, p, parser_retain, parser_release, parser_describe};
    CFXMLParserRef parser = data ? CFXMLParserCreate(ALLOC(0), data, url, options, (int32_t)version, &cb, &cx)
                                 : CFXMLParserCreateWithDataFromURL(ALLOC(0), url, options, (int32_t)version, &cb, &cx);
    parser_release(p);
    return parser;
}

BRIDGE(b_CFXMLParserCreate)
{
    RGIVE(c, make_parser(c, obj(c, 1), obj(c, 2), A(c, 3), A(c, 4), A(c, 5), A(c, 6)));
}

BRIDGE(b_CFXMLParserCreateWithDataFromURL)
{
    CFURLRef url = obj(c, 1);
    RGIVE(c, url ? make_parser(c, NULL, url, A(c, 2), A(c, 3), A(c, 4), A(c, 5)) : NULL);
}

BRIDGE(b_CFXMLParserGetCallBacks)
{
    struct parser *p = parser_of(obj(c, 0));
    if (!A(c, 1)) return;
    for (int k = 0; k < 6; ++k) gw32(A(c, 1) + 4 * (uint32_t)k, p ? p->callbacks[k] : 0);
}

BRIDGE(b_CFXMLParserGetContext)
{
    struct parser *p = parser_of(obj(c, 0));
    if (!A(c, 1)) return;
    for (int k = 0; k < 5; ++k) gw32(A(c, 1) + 4 * (uint32_t)k, p ? p->context[k] : 0);
}

BRIDGE(b_CFXMLParserGetDocument)
{
    CFXMLParserRef parser = obj(c, 0);
    R32(c, parser ? W(CFXMLParserGetDocument(parser)) : 0);
}

struct port_record {
    uint32_t callout;
    uint32_t invalidation;
    uint32_t context[5];
    int references;
    CFMachPortRef port;
    struct port_record *next;
};

static struct port_record *port_records;
static pthread_mutex_t port_lock = PTHREAD_MUTEX_INITIALIZER;

static const void *port_retain(const void *info)
{
    struct port_record *r = (struct port_record *)info;
    if (__atomic_add_fetch(&r->references, 1, __ATOMIC_ACQ_REL) == 1 && r->context[2]) {
        const uint32_t args[] = {r->context[1]};
        r->context[1] = (uint32_t)cpu_call(r->context[2], args, 1);
    }
    return info;
}

static void port_release(const void *info)
{
    struct port_record *r = (struct port_record *)info;
    if (__atomic_sub_fetch(&r->references, 1, __ATOMIC_ACQ_REL) > 0) return;
    if (r->context[3]) {
        const uint32_t args[] = {r->context[1]};
        cpu_call(r->context[3], args, 1);
    }
    pthread_mutex_lock(&port_lock);
    for (struct port_record **link = &port_records; *link; link = &(*link)->next)
        if (*link == r) {
            *link = r->next;
            break;
        }
    pthread_mutex_unlock(&port_lock);
    free(r);
}

static CFStringRef port_describe(const void *info)
{
    const struct port_record *r = info;
    const uint32_t args[] = {r->context[1]};
    return s32_cf_from_guest((uint32_t)cpu_call(r->context[4], args, 1));
}

static void port_callout(CFMachPortRef port, void *msg, CFIndex size, void *info)
{
    struct port_record *r = info;
    if (!r->callout) return;
    uint32_t copy = 0;
    if (msg && size > 0) {
        copy = gmalloc((size_t)size);
        memcpy(g2h(copy), msg, (size_t)size);
    }
    const uint32_t args[] = {s32_cf_to_guest(port), copy, cf_clamp_index(size), r->context[1]};
    cpu_call(r->callout, args, 4);
    if (copy) gfree(copy);
}

static struct port_record *port_of(CFMachPortRef port)
{
    if (!port) return NULL;
    pthread_mutex_lock(&port_lock);
    struct port_record *r = port_records;
    while (r && r->port != port) r = r->next;
    pthread_mutex_unlock(&port_lock);
    return r;
}

static void make_port(struct gcall *c, int with_port)
{
    unsigned callout = with_port ? 2 : 1, context = callout + 1, free_info = callout + 2;
    struct port_record *r = calloc(1, sizeof(*r));
    r->callout = A(c, callout);
    if (A(c, context))
        for (int k = 0; k < 5; ++k) r->context[k] = gr32(A(c, context) + 4 * (uint32_t)k);
    CFMachPortContext cx = {0, r, port_retain, port_release, r->context[4] ? port_describe : NULL};
    Boolean should_free = false;
    CFMachPortRef port = with_port ? CFMachPortCreateWithPort(ALLOC(0), A(c, 1), port_callout, &cx, &should_free)
                                   : CFMachPortCreate(ALLOC(0), port_callout, &cx, &should_free);
    if (!__atomic_load_n(&r->references, __ATOMIC_ACQUIRE)) {
        free(r);
        should_free = true;
    } else {
        r->port = port;
        pthread_mutex_lock(&port_lock);
        r->next = port_records;
        port_records = r;
        pthread_mutex_unlock(&port_lock);
    }
    if (A(c, free_info)) gw8(A(c, free_info), should_free ? 1 : 0);
    RGIVE(c, port);
}

BRIDGE(b_CFMachPortCreate) { make_port(c, 0); }
BRIDGE(b_CFMachPortCreateWithPort) { make_port(c, 1); }

BRIDGE(b_CFMachPortGetContext)
{
    struct port_record *r = port_of(obj(c, 0));
    if (!A(c, 1)) return;
    for (int k = 0; k < 5; ++k) gw32(A(c, 1) + 4 * (uint32_t)k, r ? r->context[k] : 0);
    gw32(A(c, 1), 0);
}

static void port_invalidated(CFMachPortRef port, void *info)
{
    struct port_record *r = port_of(port);
    if (!r || !r->invalidation) return;
    const uint32_t args[] = {s32_cf_to_guest(port), r->context[1]};
    cpu_call(r->invalidation, args, 2);
}

BRIDGE(b_CFMachPortSetInvalidationCallBack)
{
    CFMachPortRef port = obj(c, 0);
    struct port_record *r = port_of(port);
    if (!r) {
        if (port && A(c, 1)) s32_warn("CFMachPortSetInvalidationCallBack: port 0x%08x was not created by the guest", A(c, 0));
        return;
    }
    r->invalidation = A(c, 1);
    CFMachPortSetInvalidationCallBack(port, A(c, 1) ? port_invalidated : NULL);
}

BRIDGE(b_CFMachPortGetInvalidationCallBack)
{
    struct port_record *r = port_of(obj(c, 0));
    R32(c, r ? r->invalidation : 0);
}

BRIDGE(b_CFMessagePortSetDispatchQueue)
{
    CFMessagePortRef port = obj(c, 0);
    if (port) CFMessagePortSetDispatchQueue(port, s32_dispatch_queue_host(A(c, 1)));
}

void s32_main_run_loop(void (*work)(void))
{
    CFRunLoopPerformBlock(CFRunLoopGetMain(), kCFRunLoopCommonModes, ^{ work(); });
    CFRunLoopWakeUp(CFRunLoopGetMain());
}

BRIDGE(b_CFRunLoopPerformBlock)
{
    CFRunLoopRef rl = obj(c, 0);
    CFTypeRef mode = obj(c, 1);
    if (!rl || !mode || !A(c, 2)) return;
    uint32_t block = s32_block_copy(A(c, 2));
    CFRunLoopPerformBlock(rl, mode, ^{
        s32_block_invoke(block);
        s32_block_release(block);
    });
}

struct notice {
    CFUserNotificationRef host;
    CFMutableDictionaryRef fake;
    uint32_t callout;
    CFOptionFlags response;
    CFDictionaryRef answer;
    int answered;
    struct notice *next;
};

static struct notice *notices;
static pthread_mutex_t notice_lock = PTHREAD_MUTEX_INITIALIZER;

static struct notice *notice_of(const void *object)
{
    pthread_mutex_lock(&notice_lock);
    struct notice *n = notices;
    while (n && n->host != object && (const void *)n->fake != object) n = n->next;
    pthread_mutex_unlock(&notice_lock);
    return n;
}

static void notice_add(struct notice *n)
{
    pthread_mutex_lock(&notice_lock);
    n->next = notices;
    notices = n;
    pthread_mutex_unlock(&notice_lock);
}

static void headless_answer(struct notice *n, CFDictionaryRef dictionary, CFOptionFlags flags)
{
    char header[256] = "", message[512] = "";
    CFStringRef h = dictionary ? CFDictionaryGetValue(dictionary, kCFUserNotificationAlertHeaderKey) : NULL;
    CFStringRef m = dictionary ? CFDictionaryGetValue(dictionary, kCFUserNotificationAlertMessageKey) : NULL;
    if (h && CFGetTypeID(h) == CFStringGetTypeID()) CFStringGetCString(h, header, sizeof(header), kCFStringEncodingUTF8);
    if (m && CFGetTypeID(m) == CFStringGetTypeID()) CFStringGetCString(m, message, sizeof(message), kCFStringEncodingUTF8);
    s32_record_alert(header, message);
    struct panel_answer a = {0};
    CFOptionFlags response = flags & kCFUserNotificationNoDefaultButtonFlag ? kCFUserNotificationCancelResponse
                                                                            : kCFUserNotificationDefaultResponse;
    if (panel_take("user notification", &a)) {
        if (a.kind == PANEL_OK) response = kCFUserNotificationDefaultResponse;
        else response = kCFUserNotificationCancelResponse;
        if (a.kind != PANEL_OK && a.kind != PANEL_CANCEL) panel_unfit("user notification", &a);
    }
    panel_free(&a);
    s32_warn("user notification \"%s\": %s; answered %s", header, message,
             response == kCFUserNotificationCancelResponse ? "cancel" : "the default button");
    n->response = response;
    n->answered = 1;
}

BRIDGE(b_CFUserNotificationCreate)
{
    CFDictionaryRef dictionary = obj(c, 5);
    CFOptionFlags flags = A(c, 3);
    if (!s32_headless()) {
        SInt32 error = 0;
        CFUserNotificationRef un = CFUserNotificationCreate(ALLOC(0), arg_double(c, 1), flags, &error, dictionary);
        if (A(c, 4)) gw32(A(c, 4), (uint32_t)error);
        if (un) {
            struct notice *n = calloc(1, sizeof(*n));
            n->host = un;
            notice_add(n);
        }
        RGIVE(c, un);
        return;
    }
    struct notice *n = calloc(1, sizeof(*n));
    n->fake = CFDictionaryCreateMutable(NULL, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    headless_answer(n, dictionary, flags);
    notice_add(n);
    if (A(c, 4)) gw32(A(c, 4), 0);
    R32(c, s32_cf_to_guest(CFRetain(n->fake)));
}

BRIDGE(b_CFUserNotificationReceiveResponse)
{
    const void *object = obj(c, 0);
    struct notice *n = notice_of(object);
    if (n && n->fake) {
        if (A(c, 3)) gw32(A(c, 3), (uint32_t)n->response);
        R32(c, 0);
        return;
    }
    CFOptionFlags response = 0;
    SInt32 result = object ? CFUserNotificationReceiveResponse((CFUserNotificationRef)object, arg_double(c, 1), &response) : -1;
    if (A(c, 3)) gw32(A(c, 3), (uint32_t)response);
    R32(c, (uint32_t)result);
}

BRIDGE(b_CFUserNotificationUpdate)
{
    const void *object = obj(c, 0);
    struct notice *n = notice_of(object);
    if (n && n->fake) {
        R32(c, 0);
        return;
    }
    R32(c, object ? (uint32_t)CFUserNotificationUpdate((CFUserNotificationRef)object, arg_double(c, 1), A(c, 3), obj(c, 4))
                  : (uint32_t)-1);
}

BRIDGE(b_CFUserNotificationCancel)
{
    const void *object = obj(c, 0);
    struct notice *n = notice_of(object);
    if (n && n->fake) {
        n->response = kCFUserNotificationCancelResponse;
        R32(c, 0);
        return;
    }
    R32(c, object ? (uint32_t)CFUserNotificationCancel((CFUserNotificationRef)object) : (uint32_t)-1);
}

BRIDGE(b_CFUserNotificationGetResponseValue)
{
    struct notice *n = notice_of(obj(c, 0));
    if (n && n->fake) {
        R32(c, 0);
        return;
    }
    const void *object = obj(c, 0);
    R32(c, object ? s32_cf_to_guest(CFUserNotificationGetResponseValue((CFUserNotificationRef)object, obj(c, 1),
                                                                       (int32_t)A(c, 2)))
                  : 0);
}

BRIDGE(b_CFUserNotificationGetResponseDictionary)
{
    struct notice *n = notice_of(obj(c, 0));
    if (n && n->fake) {
        R32(c, 0);
        return;
    }
    const void *object = obj(c, 0);
    R32(c, object ? s32_cf_to_guest(CFUserNotificationGetResponseDictionary((CFUserNotificationRef)object)) : 0);
}

static void notice_callout(CFUserNotificationRef un, CFOptionFlags flags)
{
    struct notice *n = notice_of(un);
    if (!n || !n->callout) return;
    const uint32_t args[] = {s32_cf_to_guest(un), (uint32_t)flags};
    cpu_call(n->callout, args, 2);
}

static void fake_perform(void *info)
{
    struct notice *n = info;
    if (!n->callout) return;
    const uint32_t args[] = {s32_cf_to_guest(n->fake), (uint32_t)n->response};
    cpu_call(n->callout, args, 2);
}

BRIDGE(b_CFUserNotificationCreateRunLoopSource)
{
    const void *object = obj(c, 1);
    struct notice *n = notice_of(object);
    if (!n) {
        R32(c, 0);
        return;
    }
    n->callout = A(c, 2);
    if (n->fake) {
        CFRunLoopSourceContext cx = {0};
        cx.info = n;
        cx.perform = fake_perform;
        CFRunLoopSourceRef source = CFRunLoopSourceCreate(ALLOC(0), (int32_t)A(c, 3), &cx);
        CFRunLoopSourceSignal(source);
        RGIVE(c, source);
        return;
    }
    RGIVE(c, CFUserNotificationCreateRunLoopSource(ALLOC(0), n->host, notice_callout, (int32_t)A(c, 3)));
}

static CFDictionaryRef system_version(void)
{
    int minor, bugfix;
    s32_os_version(&minor, &bugfix);
    CFStringRef number = CFStringCreateWithFormat(NULL, NULL, CFSTR("10.%d.%d"), minor, bugfix);
    CFStringRef build = CFStringCreateWithCString(NULL, s32_os_build(), kCFStringEncodingASCII);
    CFStringRef full = CFStringCreateWithFormat(NULL, NULL, CFSTR("Version %@ (Build %@)"), number, build);
    const void *keys[] = {CFSTR("ProductName"), CFSTR("ProductCopyright"), CFSTR("ProductVersion"), CFSTR("ProductUserVisibleVersion"),
                          CFSTR("ProductBuildVersion"), CFSTR("ShortVersionString"), CFSTR("FullVersionString"), CFSTR("Version"), CFSTR("Build")};
    const void *values[] = {CFSTR("Mac OS X"), CFSTR("1983-2011 Apple Inc."), number, number, build, number, full, CFSTR("Version"), CFSTR("Build")};
    CFDictionaryRef all = CFDictionaryCreate(NULL, keys, values, sizeof(keys) / sizeof(keys[0]), &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    CFRelease(number);
    CFRelease(build);
    CFRelease(full);
    return all;
}

BRIDGE(b_CFCopySystemVersionDictionary) { RGIVE(c, system_version()); }

BRIDGE(b_CFCopySystemVersionString)
{
    CFDictionaryRef all = system_version();
    CFTypeRef full = CFRetain(CFDictionaryGetValue(all, CFSTR("FullVersionString")));
    CFRelease(all);
    RGIVE(c, full);
}

static const struct bridge_def defs[] = {
    BFN("_CFCalendarComposeAbsoluteTime", b_CFCalendarComposeAbsoluteTime),
    BFN("_CFCalendarDecomposeAbsoluteTime", b_CFCalendarDecomposeAbsoluteTime),
    BFN("_CFCalendarAddComponents", b_CFCalendarAddComponents),
    BFN("_CFCalendarGetComponentDifference", b_CFCalendarGetComponentDifference),
    BFN("_CFTreeGetChildren", b_CFTreeGetChildren),
    BFN("_CFTreeApplyFunctionToChildren", b_CFTreeApplyFunctionToChildren),
    BFN("_CFTreeSortChildren", b_CFTreeSortChildren),
    BFN("_CFStringTokenizerGetCurrentSubTokens", b_CFStringTokenizerGetCurrentSubTokens),
    BFN("_CFPlugInRegisterFactoryFunction", b_CFPlugInRegisterFactoryFunction),
    BFN("_CFPlugInInstanceCreate", b_CFPlugInInstanceCreate),
    BFN("_CFCopySystemVersionString", b_CFCopySystemVersionString),
    BFN("__CFCopySystemVersionDictionary", b_CFCopySystemVersionDictionary),
    BFN("_CFPlugInInstanceCreateWithInstanceDataSize", b_CFPlugInInstanceCreateWithInstanceDataSize),
    BFN("_CFPlugInInstanceGetInstanceData", b_CFPlugInInstanceGetInstanceData),
    BFN("_CFPlugInInstanceGetInterfaceFunctionTable", b_CFPlugInInstanceGetInterfaceFunctionTable),
    BFN("_CFXMLNodeCreate", b_CFXMLNodeCreate),
    BFN("_CFXMLNodeGetInfoPtr", b_CFXMLNodeGetInfoPtr),
    BFN("_CFXMLParserCreate", b_CFXMLParserCreate),
    BFN("_CFXMLParserCreateWithDataFromURL", b_CFXMLParserCreateWithDataFromURL),
    BFN("_CFXMLParserGetCallBacks", b_CFXMLParserGetCallBacks),
    BFN("_CFXMLParserGetContext", b_CFXMLParserGetContext),
    BFN("_CFXMLParserGetDocument", b_CFXMLParserGetDocument),
    BFN("_CFMachPortCreate", b_CFMachPortCreate),
    BFN("_CFMachPortCreateWithPort", b_CFMachPortCreateWithPort),
    BFN("_CFMachPortGetContext", b_CFMachPortGetContext),
    BFN("_CFMachPortSetInvalidationCallBack", b_CFMachPortSetInvalidationCallBack),
    BFN("_CFMachPortGetInvalidationCallBack", b_CFMachPortGetInvalidationCallBack),
    BFN("_CFMessagePortSetDispatchQueue", b_CFMessagePortSetDispatchQueue),
    BFN("_CFRunLoopPerformBlock", b_CFRunLoopPerformBlock),
    BFN("_CFUserNotificationCreate", b_CFUserNotificationCreate),
    BFN("_CFUserNotificationReceiveResponse", b_CFUserNotificationReceiveResponse),
    BFN("_CFUserNotificationUpdate", b_CFUserNotificationUpdate),
    BFN("_CFUserNotificationCancel", b_CFUserNotificationCancel),
    BFN("_CFUserNotificationGetResponseValue", b_CFUserNotificationGetResponseValue),
    BFN("_CFUserNotificationGetResponseDictionary", b_CFUserNotificationGetResponseDictionary),
    BFN("_CFUserNotificationCreateRunLoopSource", b_CFUserNotificationCreateRunLoopSource),
};

void cf_more_register(void)
{
    bridge_register(defs, sizeof(defs) / sizeof(defs[0]));
}
