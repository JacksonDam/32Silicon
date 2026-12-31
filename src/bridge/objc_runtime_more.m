#import <Foundation/Foundation.h>

#include "objc_internal.h"
#include "../log.h"

uint32_t s32_guest_image_name(struct gimage *image);

#pragma clang diagnostic ignored "-Wdeprecated-declarations"

/* legacy layouts: method {sel, types, imp}; ivar {name, type, offset}; property {name, attributes}; protocol {isa, name, protocols, methods, class methods} */

enum { GC_IVAR_LAYOUT = 40, GC_EXT = 44, GCLS_CONSTRUCTING = 0x200000, EXTRA = 0x10 };

static const char *text_at(uint32_t address) { return address ? g2h(address) : ""; }

static uint32_t list_out(const uint32_t *items, uint32_t count, uint32_t out)
{
    if (out) gw32(out, count);
    if (!count) return 0;
    uint32_t list = gcalloc(count + 1, 4);
    for (uint32_t k = 0; k < count; ++k) gw32(list + 4 * k, items[k]);
    return list;
}

struct items {
    uint32_t *values;
    uint32_t count, capacity;
};

static void add_item(struct items *list, uint32_t value)
{
    if (list->count == list->capacity) {
        list->capacity = list->capacity ? 2 * list->capacity : 16;
        list->values = realloc(list->values, 4 * list->capacity);
    }
    list->values[list->count++] = value;
}

static uint32_t items_out(struct items *list, uint32_t out)
{
    uint32_t result = list_out(list->values, list->count, out);
    free(list->values);
    return result;
}

/* instance variables */

BRIDGE(b_class_copyIvarList)
{
    struct gclass *g = gclass_at(A(c, 0));
    struct items found = {0};
    uint32_t list = g ? g->ivars : 0;
    for (uint32_t k = 0; list && k < gr32(list); ++k)
        if (gr32(list + 4 + 12 * k)) add_item(&found, list + 4 + 12 * k);
    R32(c, items_out(&found, A(c, 1)));
}

BRIDGE(b_class_addIvar)
{
    struct gclass *g = gclass_at(A(c, 0));
    if (!g || g->meta || !(gr32(g->addr + GC_INFO) & GCLS_CONSTRUCTING) || (A(c, 1) && gclass_find_ivar(g, AS(c, 1), NULL))) {
        R32(c, 0);
        return;
    }
    uint32_t count = g->ivars ? gr32(g->ivars) : 0, align = 1u << (A(c, 3) & 31);
    uint32_t offset = (g->instance_size + align - 1) & ~(align - 1);
    uint32_t list = grealloc(g->ivars, 4 + 12 * (count + 1));
    gw32(list, count + 1);
    gw32(list + 4 + 12 * count, A(c, 1) ? gstrdup(AS(c, 1)) : 0);
    gw32(list + 8 + 12 * count, A(c, 4) ? gstrdup(AS(c, 4)) : 0);
    gw32(list + 12 + 12 * count, offset);
    g->ivars = list;
    g->instance_size = offset + A(c, 2);
    gw32(g->addr + GC_IVARS, list);
    gw32(g->addr + GC_SIZE, g->instance_size);
    R32(c, 1);
}

BRIDGE(b_class_getClassVariable)
{
    uint32_t cls = A(c, 0);
    struct gclass *g = cls ? gclass_at(gr32(cls + GC_ISA)) : NULL;
    R32(c, g && AS(c, 1) ? gclass_find_ivar(g, AS(c, 1), NULL) : 0);
}

BRIDGE(b_object_getIvar)
{
    uint32_t object = A(c, 0), ivar = A(c, 1);
    R32(c, object && ivar && objc_receiver_class(object) ? gr32(object + gr32(ivar + 8)) : 0);
}
BRIDGE(b_object_setIvar)
{
    uint32_t object = A(c, 0), ivar = A(c, 1);
    if (object && ivar && objc_receiver_class(object)) gw32(object + gr32(ivar + 8), A(c, 2));
}

BRIDGE(b_class_getIvarLayout) { R32(c, gclass_at(A(c, 0)) ? gr32(A(c, 0) + GC_IVAR_LAYOUT) : 0); }
BRIDGE(b_class_setIvarLayout) { if (gclass_at(A(c, 0))) gw32(A(c, 0) + GC_IVAR_LAYOUT, A(c, 1) ? gstrdup(AS(c, 1)) : 0); }

static uint32_t class_extension(uint32_t cls)
{
    if (!gclass_at(cls)) return 0;
    uint32_t ext = gr32(cls + GC_EXT);
    return ext && gmem_is_mapped(ext, 12) && gr32(ext) >= 12 && gr32(ext) < 256 ? ext : 0;
}
BRIDGE(b_class_getWeakIvarLayout) { uint32_t ext = class_extension(A(c, 0)); R32(c, ext ? gr32(ext + 4) : 0); }
BRIDGE(b_class_setWeakIvarLayout)
{
    uint32_t cls = A(c, 0), ext = class_extension(cls);
    if (!ext && gclass_at(cls)) {
        ext = gcalloc(1, 12);
        gw32(ext, 12);
        gw32(cls + GC_EXT, ext);
    }
    if (ext) gw32(ext + 4, A(c, 1) ? gstrdup(AS(c, 1)) : 0);
}

/* properties */

static void add_properties(struct items *found, uint32_t list)
{
    if (!list || !gmem_is_mapped(list, 8) || gr32(list) < 8 || gr32(list) > 64) return;
    for (uint32_t k = 0; k < gr32(list + 4); ++k) add_item(found, list + 8 + gr32(list) * k);
}

static struct umap host_properties;

static uint32_t host_property(objc_property_t p)
{
    if (!p) return 0;
    uint64_t v = 0;
    s32_rlock_lock(&objc_lock);
    if (!umap_get(&host_properties, (uintptr_t)p, &v)) {
        uint32_t entry = gcalloc(1, 8);
        gw32(entry, gstrdup(property_getName(p)));
        gw32(entry + 4, gstrdup(property_getAttributes(p)));
        umap_put(&host_properties, (uintptr_t)p, v = entry);
    }
    s32_rlock_unlock(&objc_lock);
    return (uint32_t)v;
}

static void own_properties(struct items *found, uint32_t cls)
{
    struct gclass *g = gclass_at(cls);
    if (g) {
        for (struct gprops *extra = g->properties; extra; extra = extra->next) add_properties(found, extra->list);
        uint32_t ext = class_extension(cls);
        if (ext) add_properties(found, gr32(ext + 8));
        return;
    }
    Class host = objc_class_host(cls);
    unsigned n = 0;
    objc_property_t *list = host ? class_copyPropertyList(host, &n) : NULL;
    for (unsigned k = 0; k < n; ++k) add_item(found, host_property(list[k]));
    free(list);
}

BRIDGE(b_class_copyPropertyList)
{
    struct items found = {0};
    if (A(c, 0)) own_properties(&found, A(c, 0));
    R32(c, items_out(&found, A(c, 1)));
}

BRIDGE(b_class_getProperty)
{
    uint32_t result = 0;
    for (uint32_t cls = AS(c, 1) ? A(c, 0) : 0; cls && !result; cls = gr32(cls + GC_SUPER)) {
        if (!gclass_at(cls)) {
            result = host_property(class_getProperty(objc_class_host(cls), AS(c, 1)));
            break;
        }
        struct items found = {0};
        own_properties(&found, cls);
        for (uint32_t k = 0; k < found.count && !result; ++k)
            if (!strcmp(text_at(gr32(found.values[k])), AS(c, 1))) result = found.values[k];
        free(found.values);
    }
    R32(c, result);
}
BRIDGE(b_property_getName) { R32(c, gr32(A(c, 0))); }
BRIDGE(b_property_getAttributes) { R32(c, gr32(A(c, 0) + 4)); }

/* protocols */

static uint32_t guest_protocol(Protocol *p)
{
    return p ? objc_protocol_named(protocol_getName(p)) : 0;
}

static void add_protocols(struct items *found, uint32_t list)
{
    for (; list; list = gr32(list))
        for (uint32_t k = 0; k < gr32(list + 4); ++k) {
            uint32_t p = gr32(list + 8 + 4 * k);
            int seen = !p;
            for (uint32_t j = 0; j < found->count && !seen; ++j) seen = found->values[j] == p;
            if (!seen) add_item(found, p);
        }
}

BRIDGE(b_class_copyProtocolList)
{
    struct items found = {0};
    struct gclass *g = gclass_at(A(c, 0));
    if (g) add_protocols(&found, (g->meta ? g->peer : g)->protocols);
    else if (A(c, 0)) {
        unsigned n = 0;
        Protocol **list = class_copyProtocolList(objc_class_host(A(c, 0)), &n);
        for (unsigned k = 0; k < n; ++k) add_item(&found, guest_protocol(list[k]));
        free(list);
    }
    R32(c, items_out(&found, A(c, 1)));
}
BRIDGE(b_protocol_copyProtocolList)
{
    struct items found = {0};
    if (A(c, 0)) add_protocols(&found, gr32(A(c, 0) + 8));
    R32(c, items_out(&found, A(c, 1)));
}
BRIDGE(b_objc_copyProtocolList)
{
    __block struct items found = {0};
    objc_each_protocol(^(uint32_t p) { add_item(&found, p); });
    R32(c, items_out(&found, A(c, 0)));
}

static int protocol_inherits(uint32_t protocol, const char *name, int depth)
{
    if (!protocol || depth > 16) return 0;
    if (!strcmp(text_at(gr32(protocol + 4)), name)) return 1;
    for (uint32_t list = gr32(protocol + 8); list; list = gr32(list))
        for (uint32_t k = 0; k < gr32(list + 4); ++k)
            if (protocol_inherits(gr32(list + 8 + 4 * k), name, depth + 1)) return 1;
    return 0;
}
BRIDGE(b_protocol_conformsToProtocol) { R32(c, A(c, 0) && A(c, 1) && protocol_inherits(A(c, 0), text_at(gr32(A(c, 1) + 4)), 0)); }
BRIDGE(b_protocol_isEqual)
{
    uint32_t a = A(c, 0), b = A(c, 1);
    R32(c, a == b || (a && b && !strcmp(text_at(gr32(a + 4)), text_at(gr32(b + 4)))));
}

static uint32_t protocol_methods(uint32_t protocol, int required, int instance)
{
    if (required) return gr32(protocol + (instance ? 12 : 16));
    uint32_t ext = objc_protocol_extension(protocol);
    return ext && gmem_is_mapped(ext, 16) && gr32(ext) >= 12 ? gr32(ext + (instance ? 4 : 8)) : 0;
}

/* a protocol the program did not define: its host counterpart answers */
static Protocol *foreign_protocol(uint32_t protocol)
{
    return objc_protocol_is_mirror(protocol) ? objc_getProtocol(text_at(gr32(protocol + 4))) : nil;
}

BRIDGE(b_protocol_copyMethodDescriptionList)
{
    uint32_t protocol = A(c, 0), out = A(c, 3), list = 0, count = 0;
    Protocol *host = protocol ? foreign_protocol(protocol) : nil;
    if (host) {
        struct objc_method_description *d = protocol_copyMethodDescriptionList(host, (BOOL)(A(c, 1) & 0xff), (BOOL)(A(c, 2) & 0xff), &count);
        if (count) list = gcalloc(count + 1, 8);
        for (uint32_t k = 0; k < count; ++k) {
            gw32(list + 8 * k, sel_guest(d[k].name));
            gw32(list + 8 * k + 4, gstrdup(d[k].types));
        }
        free(d);
    } else if (protocol) {
        uint32_t source = protocol_methods(protocol, A(c, 1) & 0xff, A(c, 2) & 0xff);
        count = source ? gr32(source) : 0;
        if (count) memcpy(g2h(list = gcalloc(count + 1, 8)), g2h(source + 4), 8 * count);
    }
    if (out) gw32(out, count);
    R32(c, list);
}

static uint32_t described(uint32_t protocol, uint32_t sel, int required, int instance, int depth)
{
    if (!protocol || depth > 16) return 0;
    uint32_t list = protocol_methods(protocol, required, instance);
    for (uint32_t k = 0; list && k < gr32(list); ++k)
        if (sel_canonical(gr32(list + 4 + 8 * k)) == sel) return list + 4 + 8 * k;
    for (uint32_t inner = gr32(protocol + 8); inner; inner = gr32(inner))
        for (uint32_t k = 0; k < gr32(inner + 4); ++k) {
            uint32_t found = described(gr32(inner + 8 + 4 * k), sel, required, instance, depth + 1);
            if (found) return found;
        }
    return 0;
}
BRIDGE(b_protocol_getMethodDescription)
{
    uint32_t protocol = A(c, 0), sel = sel_canonical(A(c, 1));
    Protocol *host = protocol ? foreign_protocol(protocol) : nil;
    if (host) {
        struct objc_method_description d = protocol_getMethodDescription(host, sel_host(sel), (BOOL)(A(c, 2) & 0xff), (BOOL)(A(c, 3) & 0xff));
        c->eax = d.name ? sel_guest(d.name) : 0;
        c->edx = d.types ? gstrdup(d.types) : 0;
        return;
    }
    uint32_t found = described(protocol, sel, A(c, 2) & 0xff, A(c, 3) & 0xff, 0);
    c->eax = found ? gr32(found) : 0;
    c->edx = found ? gr32(found + 4) : 0;
}

static uint32_t protocol_properties(uint32_t protocol)
{
    uint32_t ext = objc_protocol_extension(protocol);
    return ext && gmem_is_mapped(ext, 16) && gr32(ext) >= 16 ? gr32(ext + 12) : 0;
}
BRIDGE(b_protocol_copyPropertyList)
{
    struct items found = {0};
    if (A(c, 0)) add_properties(&found, protocol_properties(A(c, 0)));
    R32(c, items_out(&found, A(c, 1)));
}
BRIDGE(b_protocol_copyPropertyList2)
{
    struct items found = {0};
    if (A(c, 0) && (A(c, 2) & 0xff) && (A(c, 3) & 0xff)) add_properties(&found, protocol_properties(A(c, 0)));
    R32(c, items_out(&found, A(c, 1)));
}
static uint32_t protocol_property(uint32_t protocol, const char *name, int depth)
{
    if (!protocol || depth > 16) return 0;
    struct items found = {0};
    uint32_t result = 0;
    add_properties(&found, protocol_properties(protocol));
    for (uint32_t k = 0; k < found.count && !result; ++k)
        if (!strcmp(text_at(gr32(found.values[k])), name)) result = found.values[k];
    free(found.values);
    for (uint32_t list = gr32(protocol + 8); list && !result; list = gr32(list))
        for (uint32_t k = 0; k < gr32(list + 4) && !result; ++k) result = protocol_property(gr32(list + 8 + 4 * k), name, depth + 1);
    return result;
}
BRIDGE(b_protocol_getProperty) { R32(c, AS(c, 1) && (A(c, 2) & 0xff) && (A(c, 3) & 0xff) ? protocol_property(A(c, 0), AS(c, 1), 0) : 0); }

BRIDGE(b_class_addProtocol)
{
    uint32_t cls = A(c, 0), protocol = A(c, 1);
    struct gclass *g = cls ? gclass_at(cls) : NULL;
    if (!cls || !protocol) {
        R32(c, 0);
        return;
    }
    if (!g) {
        Protocol *host = objc_protocol_host(protocol);
        R32(c, host && class_addProtocol(objc_class_host(cls), host));
        return;
    }
    for (uint32_t list = g->protocols; list; list = gr32(list))
        for (uint32_t k = 0; k < gr32(list + 4); ++k)
            if (protocol_inherits(gr32(list + 8 + 4 * k), text_at(gr32(protocol + 4)), 0)) {
                R32(c, 0);
                return;
            }
    uint32_t node = gcalloc(1, 12);
    gw32(node + 4, 1);
    gw32(node + 8, protocol);
    objc_adopt_protocol_list(g, node);
    R32(c, 1);
}

/* properties and protocols made while the program runs */

static uint32_t property_attributes(uint32_t attributes, uint32_t count)
{
    size_t size = 1;
    for (uint32_t k = 0; k < count; ++k) size += strlen(text_at(gr32(attributes + 8 * k))) + strlen(text_at(gr32(attributes + 8 * k + 4))) + 1;
    char *text = calloc(1, size);
    for (uint32_t k = 0; k < count; ++k) {
        if (k) strlcat(text, ",", size);
        strlcat(text, text_at(gr32(attributes + 8 * k)), size);
        strlcat(text, text_at(gr32(attributes + 8 * k + 4)), size);
    }
    uint32_t made = gstrdup(text);
    free(text);
    return made;
}

static uint32_t property_list(uint32_t old, const char *name, uint32_t attributes, uint32_t count)
{
    const uint32_t before = old ? gr32(old + 4) : 0, list = gcalloc(1, 8 + 8 * (before + 1));
    gw32(list, 8);
    gw32(list + 4, before + 1);
    for (uint32_t k = 0; k < before; ++k) memcpy(g2h(list + 8 + 8 * k), g2h(old + 8 + gr32(old) * k), 8);
    gw32(list + 8 + 8 * before, gstrdup(name));
    gw32(list + 12 + 8 * before, property_attributes(attributes, count));
    return list;
}

static void put_property(struct gcall *c, int replace)
{
    struct gclass *g = A(c, 0) ? gclass_at(A(c, 0)) : NULL;
    uint32_t found = 0;
    if (!g || !AS(c, 1)) {
        R32(c, 0);
        return;
    }
    struct items present = {0};
    own_properties(&present, A(c, 0));
    for (uint32_t k = 0; k < present.count && !found; ++k)
        if (!strcmp(text_at(gr32(present.values[k])), AS(c, 1))) found = present.values[k];
    free(present.values);
    if (found && replace) gw32(found + 4, property_attributes(A(c, 2), A(c, 3)));
    if (!found) {
        struct gprops *extra = calloc(1, sizeof(*extra));
        extra->list = property_list(0, AS(c, 1), A(c, 2), A(c, 3));
        s32_rlock_lock(&objc_lock);
        extra->next = g->properties;
        g->properties = extra;
        s32_rlock_unlock(&objc_lock);
    }
    R32(c, !found);
}
BRIDGE(b_class_addProperty) { put_property(c, 0); }
BRIDGE(b_class_replaceProperty) { put_property(c, 1); }

enum { NEW_PROTOCOL = 0x57a11ed };

/* Until it is registered, a protocol's first word is NEW_PROTOCOL and its extension lies behind it. */
BRIDGE(b_objc_allocateProtocol)
{
    if (!AS(c, 0) || objc_protocol_named(AS(c, 0))) {
        R32(c, 0);
        return;
    }
    const uint32_t protocol = gcalloc(1, 20 + 16);
    gw32(protocol, NEW_PROTOCOL);
    gw32(protocol + 4, gstrdup(AS(c, 0)));
    gw32(protocol + 20, 16);
    R32(c, protocol);
}
BRIDGE(b_objc_registerProtocol)
{
    const uint32_t protocol = A(c, 0);
    if (!protocol || gr32(protocol) != NEW_PROTOCOL) return;
    gw32(protocol, protocol + 20);
    objc_register_protocol(protocol);
}
BRIDGE(b_protocol_addMethodDescription)
{
    const uint32_t protocol = A(c, 0), instance = A(c, 4) & 0xff;
    if (!protocol || gr32(protocol) != NEW_PROTOCOL || !A(c, 1)) return;
    const uint32_t slot = A(c, 3) & 0xff ? protocol + (instance ? 12 : 16) : protocol + 20 + (instance ? 4 : 8);
    const uint32_t old = gr32(slot), before = old ? gr32(old) : 0, list = gcalloc(1, 4 + 8 * (before + 1));
    if (before) memcpy(g2h(list + 4), g2h(old + 4), 8 * before);
    gw32(list, before + 1);
    gw32(list + 4 + 8 * before, A(c, 1));
    gw32(list + 8 + 8 * before, A(c, 2) ? gstrdup(AS(c, 2)) : 0);
    gw32(slot, list);
}
BRIDGE(b_protocol_addProtocol)
{
    if (!A(c, 0) || !A(c, 1) || gr32(A(c, 0)) != NEW_PROTOCOL) return;
    const uint32_t node = gcalloc(1, 12);
    gw32(node, gr32(A(c, 0) + 8));
    gw32(node + 4, 1);
    gw32(node + 8, A(c, 1));
    gw32(A(c, 0) + 8, node);
}
BRIDGE(b_protocol_addProperty)
{
    const uint32_t protocol = A(c, 0);
    if (!protocol || gr32(protocol) != NEW_PROTOCOL || !AS(c, 1) || !(A(c, 4) & 0xff) || !(A(c, 5) & 0xff)) return;
    gw32(protocol + 32, property_list(gr32(protocol + 32), AS(c, 1), A(c, 2), A(c, 3)));
}

/* methods */

BRIDGE(b_method_getDescription) { R32(c, A(c, 0)); }
BRIDGE(b_class_respondsToMethod) { R32(c, A(c, 0) && objc_method_entry(A(c, 0), A(c, 1)) != 0); }

/* argument index in a type string: 0 is the result; the offset that follows the type is the argument's place on the stack */
static const char *argument_at(uint32_t method, uint32_t index, const char **end)
{
    const char *types = method ? text_at(gr32(method + 4)) : "";
    for (uint32_t k = 0; *types; ++k) {
        const char *next = otype_next(types);
        if (next == types) break;
        if (k == index) {
            *end = next;
            return types;
        }
        while (*next == '+' || *next == '-' || (*next >= '0' && *next <= '9')) ++next;
        types = next;
    }
    return NULL;
}

static uint32_t copy_type(uint32_t method, uint32_t index)
{
    const char *end, *start = argument_at(method, index, &end);
    if (!start) return 0;
    uint32_t text = gmalloc((size_t)(end - start) + 1);
    memcpy(g2h(text), start, (size_t)(end - start));
    gw8(text + (uint32_t)(end - start), 0);
    return text;
}
static void store_type(uint32_t method, uint32_t index, char *out, uint32_t size)
{
    const char *end, *start = argument_at(method, index, &end);
    if (!out || !size) return;
    strncpy(out, "", size);
    if (start) memcpy(out, start, (size_t)(end - start) < size ? (size_t)(end - start) : size);
}
BRIDGE(b_method_copyReturnType) { R32(c, copy_type(A(c, 0), 0)); }
BRIDGE(b_method_copyArgumentType) { R32(c, copy_type(A(c, 0), A(c, 1) + 1)); }
BRIDGE(b_method_getReturnType) { store_type(A(c, 0), 0, AP(c, 1), A(c, 2)); }
BRIDGE(b_method_getArgumentType) { store_type(A(c, 0), A(c, 1) + 1, AP(c, 2), A(c, 3)); }

static uint32_t argument_bytes(uint32_t method)
{
    const char *end = NULL;
    return argument_at(method, 0, &end) ? (uint32_t)strtoul(end, NULL, 10) : 0;
}
BRIDGE(b_method_getSizeOfArguments) { R32(c, argument_bytes(A(c, 0))); }
BRIDGE(b_method_getArgumentInfo)
{
    const char *end = NULL, *first = NULL, *start = argument_at(A(c, 0), A(c, 1) + 1, &end);
    argument_at(A(c, 0), 1, &first);
    if (A(c, 2)) gw32(A(c, 2), start ? h2g(start) : 0);
    if (A(c, 3)) gw32(A(c, 3), start && first ? (uint32_t)(strtol(end, NULL, 10) - strtol(first, NULL, 10)) : 0);
    R32(c, A(c, 1));
}

static void invoke(struct gcall *c, uint32_t function, const uint32_t *args, uint32_t count, char kind)
{
    if (kind == 'f' || kind == 'd') {
        RD(c, cpu_call_fp(function, args, count));
        return;
    }
    R64(c, cpu_call(function, args, count));
}
static void invoke_method(struct gcall *c, int stret)
{
    uint32_t method = A(c, 1 + (uint32_t)stret), args[64], count = argument_bytes(method) / 4 + (uint32_t)stret;
    if (count < 2) count = 2;
    if (count > 64) count = 64;
    for (uint32_t k = 0; k < count; ++k) args[k] = A(c, k);
    args[1 + stret] = gr32(method);
    const char *end, *type = argument_at(method, 0, &end);
    invoke(c, gr32(method + 8), args, count, type ? *otype_skip_qualifiers(type) : 'v');
    if (stret) c->pop = 4;
}
BRIDGE(b_method_invoke) { invoke_method(c, 0); }
BRIDGE(b_method_invoke_stret) { invoke_method(c, 1); }

BRIDGE(b_objc_msgSendv)
{
    uint32_t count = A(c, 2) / 4, send = loader_lookup_global("_objc_msgSend");
    R64(c, cpu_call(send, AP(c, 3), count < 2 ? 2 : count));
}
BRIDGE(b_objc_msgSendv_fpret)
{
    uint32_t count = A(c, 2) / 4, send = loader_lookup_global("_objc_msgSend_fpret");
    RD(c, cpu_call_fp(send, AP(c, 3), count < 2 ? 2 : count));
}
BRIDGE(b_objc_msgSendv_stret)
{
    uint32_t count = A(c, 3) / 4, send = loader_lookup_global("_objc_msgSend_stret"), args[65] = {A(c, 0)};
    if (count < 2) count = 2;
    if (count > 64) count = 64;
    memcpy(args + 1, AP(c, 4), 4 * count);
    cpu_call(send, args, count + 1);
}

BRIDGE(b_class_addMethods)
{
    uint32_t list = A(c, 1);
    for (uint32_t k = 0; list && k < gr32(list + 4); ++k) {
        uint32_t m = list + 8 + 12 * k;
        objc_add_method(A(c, 0), sel_guest_name(text_at(gr32(m))), gr32(m + 8), gr32(m + 4), 1, NULL);
    }
}
BRIDGE(b_class_removeMethods)
{
    struct gclass *g = gclass_at(A(c, 0));
    uint32_t list = A(c, 1);
    s32_rlock_lock(&objc_lock);
    for (uint32_t k = 0; g && list && k < gr32(list + 4); ++k) umap_del(&g->methods, sel_canonical(gr32(list + 8 + 12 * k)));
    s32_rlock_unlock(&objc_lock);
    gclass_flush_cache();
}
BRIDGE(b_class_nextMethodList)
{
    struct gclass *g = gclass_at(A(c, 0));
    uint32_t cursor = A(c, 1), count = 0;
    if (!g || !cursor || gr32(cursor)) {
        R32(c, 0);
        return;
    }
    s32_rlock_lock(&objc_lock);
    uint32_t list = gcalloc(1, 8 + 12 * (g->methods.count + 1));
    for (uint32_t k = 0; k < g->methods.capacity; ++k)
        if (g->methods.keys[k]) memcpy(g2h(list + 8 + 12 * count++), g2h(((struct gmethod *)(uintptr_t)g->methods.values[k])->entry), 12);
    s32_rlock_unlock(&objc_lock);
    gw32(list + 4, count);
    gw32(cursor, 1);
    R32(c, count ? list : 0);
}

/* classes made while the program runs */

static uint32_t new_pair(uint32_t super, const char *name, uint32_t extra)
{
    uint32_t cls = gcalloc(1, GC_STRUCT + EXTRA + extra), meta = gcalloc(1, GC_STRUCT + EXTRA), text = gstrdup(name);
    uint32_t root = super;
    while (root && gr32(root + GC_SUPER)) root = gr32(root + GC_SUPER);
    gw32(cls + GC_ISA, meta);
    gw32(cls + GC_SUPER, super);
    gw32(cls + GC_NAME, text);
    gw32(cls + GC_INFO, GCLS_CLASS | GCLS_CONSTRUCTING);
    gw32(cls + GC_SIZE, super ? gr32(super + GC_SIZE) : 4);
    gw32(meta + GC_ISA, root ? gr32(root + GC_ISA) : meta);
    gw32(meta + GC_SUPER, super ? gr32(super + GC_ISA) : cls);
    gw32(meta + GC_NAME, text);
    gw32(meta + GC_INFO, GCLS_META | GCLS_CONSTRUCTING);
    gw32(meta + GC_SIZE, GC_STRUCT);
    return cls;
}

BRIDGE(b_objc_allocateClassPair)
{
    if (!AS(c, 1) || objc_guest_class_named(AS(c, 1)) || (A(c, 0) && gr32(A(c, 0) + GC_INFO) & GCLS_CONSTRUCTING)) {
        R32(c, 0);
        return;
    }
    uint32_t cls = new_pair(A(c, 0), AS(c, 1), A(c, 2));
    objc_class_begin(cls, A(c, 0));
    R32(c, cls);
}

static void clear_construction(uint32_t cls)
{
    gw32(cls + GC_INFO, gr32(cls + GC_INFO) & ~(uint32_t)GCLS_CONSTRUCTING);
    gw32(gr32(cls + GC_ISA) + GC_INFO, gr32(gr32(cls + GC_ISA) + GC_INFO) & ~(uint32_t)GCLS_CONSTRUCTING);
}

BRIDGE(b_objc_registerClassPair)
{
    uint32_t cls = A(c, 0);
    struct gclass *g = cls ? gclass_at(cls) : NULL;
    if (!g || !(gr32(cls + GC_INFO) & GCLS_CONSTRUCTING)) return;
    clear_construction(cls);
    objc_class_finish(g);
}

BRIDGE(b_objc_disposeClassPair)
{
    struct gclass *g = A(c, 0) ? gclass_at(A(c, 0)) : NULL;
    if (g && !g->meta) objc_class_forget(g);
}

BRIDGE(b_objc_duplicateClass)
{
    struct gclass *from = gclass_at(A(c, 0));
    if (!from || !AS(c, 1) || objc_guest_class_named(AS(c, 1))) {
        R32(c, 0);
        return;
    }
    uint32_t super = gr32(from->addr + GC_SUPER), cls = new_pair(super, AS(c, 1), A(c, 2));
    objc_class_begin(cls, super);
    struct gclass *g = gclass_at(cls);
    g->ivars = from->ivars;
    g->protocols = from->protocols;
    g->instance_size = from->instance_size;
    gw32(cls + GC_IVARS, g->ivars);
    gw32(cls + GC_PROTOCOLS, g->protocols);
    gw32(cls + GC_SIZE, g->instance_size);
    for (int meta = 0; meta < 2; ++meta) {
        struct gclass *source = meta ? from->peer : from;
        for (uint32_t k = 0; k < source->methods.capacity; ++k) {
            if (!source->methods.keys[k]) continue;
            struct gmethod *m = (struct gmethod *)(uintptr_t)source->methods.values[k];
            objc_add_method(meta ? g->peer->addr : cls, m->sel, m->imp, m->types, 1, NULL);
        }
    }
    clear_construction(cls);
    objc_class_finish(g);
    R32(c, cls);
}

BRIDGE(b_objc_addClass)
{
    uint32_t cls = A(c, 0);
    if (!cls || gclass_at(cls) || !gr32(cls + GC_ISA)) return;
    objc_class_begin(cls, gr32(cls + GC_SUPER));
    objc_class_finish(gclass_at(cls));
}

static void set_superclass(struct gclass *g, uint32_t super)
{
    struct gclass *s = gclass_at(super);
    g->super = s;
    g->peer->super = s ? s->peer : NULL;
    g->native = s ? s->native : objc_class_host(super);
    g->peer->native = object_getClass((id)g->native);
    gw32(g->addr + GC_SUPER, super);
    gw32(gr32(g->addr + GC_ISA) + GC_SUPER, gr32(super + GC_ISA));
    if (g->shadow) class_setSuperclass(g->shadow, s ? s->shadow : g->native);
    gclass_flush_cache();
}

BRIDGE(b_class_setSuperclass)
{
    uint32_t cls = A(c, 0), super = A(c, 1);
    struct gclass *g = gclass_at(cls);
    uint32_t old = cls ? gr32(cls + GC_SUPER) : 0;
    if (g && super && !g->meta) set_superclass(g, super);
    R32(c, old);
}

/* what the host makes of the original class is an imposter too */
static void redirect_allocation(Class original, Class imposter)
{
    SEL sel = @selector(allocWithZone:);
    Class meta = object_getClass((id)original);
    Method method = class_getInstanceMethod(meta, sel);
    id (*old)(Class, SEL, NSZone *) = (id (*)(Class, SEL, NSZone *))method_getImplementation(method);
    IMP redirected = imp_implementationWithBlock(^id(Class self, NSZone *zone) {
        return self == original ? [imposter allocWithZone:zone] : old(self, sel, zone);
    });
    class_replaceMethod(meta, sel, redirected, method_getTypeEncoding(method));
}

static void pose(uint32_t imposter, uint32_t original)
{
    struct gclass *g = gclass_at(imposter);
    if (!g || g->meta || gr32(imposter + GC_SUPER) != original) return;
    s32_rlock_lock(&objc_lock);
    objc_each_class(^(struct gclass *k) {
        if (k != g && k->resolved && gr32(k->addr + GC_SUPER) == original) set_superclass(k, imposter);
    });
    for (struct gimage *i = loader_images; i; i = i->next) {
        const struct gsection *refs = loader_section(i, "__OBJC", "__cls_refs");
        for (uint32_t a = refs ? refs->addr : 0; refs && a + 4 <= refs->addr + refs->size; a += 4)
            if (gr32(a) == original) gw32(a, imposter);
    }
    objc_set_posed(original, imposter);
    uint32_t name = gr32(original + GC_NAME);
    char hidden[256];
    snprintf(hidden, sizeof(hidden), "%%%s", text_at(name));
    gw32(imposter + GC_NAME, name);
    gw32(gr32(imposter + GC_ISA) + GC_NAME, name);
    gw32(original + GC_NAME, gstrdup(hidden));
    s32_rlock_unlock(&objc_lock);
    if (!gclass_at(original) && g->shadow) redirect_allocation(objc_class_host(original), g->shadow);
    gclass_flush_cache();
}

BRIDGE(b_class_poseAs)
{
    pose(A(c, 0), A(c, 1));
    R32(c, A(c, 0));
}

@implementation NSObject (S32Posing)
+ (void)s32_poseAsClass:(Class)original { pose(objc_mirror(self), objc_mirror(original)); }
@end

BRIDGE(b_objc_getOrigClass) { R32(c, objc_original_class_named(AS(c, 0))); }

/* images */

BRIDGE(b_class_getImageName)
{
    struct gclass *g = A(c, 0) ? gclass_at(A(c, 0)) : NULL;
    if (g) {
        R32(c, s32_guest_image_name(g->image));
        return;
    }
    const char *path = A(c, 0) ? class_getImageName(objc_class_host(A(c, 0))) : NULL;
    R32(c, path ? objc_guest_cstring(path) : 0);
}
BRIDGE(b_objc_copyImageNames)
{
    struct items found = {0};
    for (struct gimage *i = loader_images; i; i = i->next)
        if (!i->runtime && i->path && loader_section(i, "__OBJC", "__module_info")) add_item(&found, gstrdup(gp(s32_guest_image_name(i))));
    R32(c, items_out(&found, A(c, 0)));
}
BRIDGE(b_objc_copyClassNamesForImage)
{
    __block struct items found = {0};
    objc_each_class(^(struct gclass *g) {
        if (g->image && g->image->path && AS(c, 0) && !strcmp(gp(s32_guest_image_name(g->image)), AS(c, 0))) add_item(&found, gr32(g->addr + GC_NAME));
    });
    R32(c, items_out(&found, A(c, 1)));
}

/* objects */

static uint32_t copy_object(uint32_t object, uint32_t extra)
{
    if (!object) return 0;
    struct gclass *g = objc_receiver_class(object);
    id host = objc_from_guest(object);
    if (!host) return 0;
    id copy = object_copy(host, g ? 0 : extra);
    if (!g) return objc_to_guest(copy);
    uint32_t result = objc_twin_with_extra(copy, extra), size = g->instance_size + extra;
    if (size > 4) memcpy(g2h(result + 4), g2h(object + 4), size - 4);
    return result;
}
BRIDGE(b_object_copy) { R32(c, copy_object(A(c, 0), A(c, 1))); }
BRIDGE(b_object_dispose)
{
    id object = objc_from_guest(A(c, 0));
    if (object) objc_dispose(object);
    R32(c, 0);
}
static uint32_t realloc_object(uint32_t object, uint32_t size)
{
    struct gclass *g = objc_receiver_class(object);
    if (!g) return object;
    uint32_t copy = copy_object(object, size > g->instance_size ? size - g->instance_size : 0);
    id old = objc_from_guest(object);
    objc_dispose(old);
    return copy;
}
BRIDGE(b_object_realloc) { R32(c, realloc_object(A(c, 0), A(c, 1))); }

/* what a program without garbage collection sees */

BRIDGE(b_nothing) { (void)c; }
BRIDGE(b_no) { R32(c, 0); }
BRIDGE(b_yes) { R32(c, 1); }
static uint32_t swap_handler(uint32_t *cell, uint32_t value)
{
    uint32_t old = *cell;
    *cell = value;
    return old;
}
static uint32_t forward_handler;
BRIDGE(b_objc_setForwardHandler) { swap_handler(&forward_handler, A(c, 0)); }
BRIDGE(b_objc_setClassHandler) { swap_handler(&objc_class_handler, A(c, 0)); }
BRIDGE(b_objc_setEnumerationMutationHandler) { objc_set_mutation_handler(A(c, 0)); }
BRIDGE(b_swap_pointer)
{
    uint32_t expected = A(c, 0);
    R32(c, __atomic_compare_exchange_n((uint32_t *)AP(c, 2), &expected, A(c, 1), 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST));
}
BRIDGE(b_assign)
{
    gw32(A(c, 1), A(c, 0));
    R32(c, A(c, 0));
}
BRIDGE(b_assign_ivar)
{
    gw32(A(c, 1) + A(c, 2), A(c, 0));
    R32(c, A(c, 0));
}
BRIDGE(b_read_weak) { R32(c, gr32(A(c, 0))); }

extern id host_storeWeakOrNil(id *, id) __asm("_objc_storeWeakOrNil");
extern id host_loadWeakRetained(id *) __asm("_objc_loadWeakRetained");

/* the guest's weak variables by address; each has a weak reference of the host's behind it */
static struct umap weak_slots;
static pthread_mutex_t weak_lock = PTHREAD_MUTEX_INITIALIZER;

static uint32_t weak_store(uint32_t slot, uint32_t object)
{
    id host = objc_from_guest(object), *box = NULL;
    uint64_t v = 0;
    pthread_mutex_lock(&weak_lock);
    if (umap_get(&weak_slots, slot, &v)) box = (id *)(uintptr_t)v;
    if (host && !box) umap_put(&weak_slots, slot, (uintptr_t)(box = calloc(1, sizeof(id))));
    id stored = box ? host_storeWeakOrNil(box, host) : nil;
    if (box && !stored) {
        umap_del(&weak_slots, slot);
        free(box);
    }
    gw32(slot, stored ? object : 0);
    pthread_mutex_unlock(&weak_lock);
    return stored ? object : 0;
}

static uint32_t weak_load(uint32_t slot)
{
    uint64_t v = 0;
    pthread_mutex_lock(&weak_lock);
    id object = umap_get(&weak_slots, slot, &v) ? host_loadWeakRetained((id *)(uintptr_t)v) : nil;
    pthread_mutex_unlock(&weak_lock);
    if (!object) weak_store(slot, 0);
    return objc_to_guest(object);
}

BRIDGE(b_store_weak) { R32(c, weak_store(A(c, 0), A(c, 1))); }
BRIDGE(b_destroy_weak) { weak_store(A(c, 0), 0); }
BRIDGE(b_objc_loadWeakRetained) { R32(c, gr32(A(c, 0)) ? weak_load(A(c, 0)) : 0); }
BRIDGE(b_objc_copyWeak)
{
    uint32_t object = gr32(A(c, 1)) ? weak_load(A(c, 1)) : 0;
    weak_store(A(c, 0), object);
    [objc_from_guest(object) release];
}
BRIDGE(b_objc_moveWeak)
{
    b_objc_copyWeak(c);
    weak_store(A(c, 1), 0);
}

BRIDGE(b_memmove_collectable)
{
    memmove(AP(c, 0), AP(c, 1), A(c, 2));
    R32(c, A(c, 0));
}
BRIDGE(b_exception_functions)
{
    static const char *names[] = {"_objc_exception_throw", "_objc_exception_try_enter", "_objc_exception_try_exit", "_objc_exception_extract", "_objc_exception_match"};
    gw32(A(c, 0), 0);
    for (unsigned k = 0; k < 5; ++k) gw32(A(c, 0) + 4 + 4 * k, loader_lookup_global(names[k]));
}
BRIDGE(b_object_new) 
{
    uint32_t cls = A(c, 0);
    struct gclass *g = gclass_at(cls);
    if (g && !g->meta && g->shadow) {
        R32(c, objc_twin_with_extra(class_createInstance(g->shadow, 0), A(c, 1)));
        return;
    }
    Class host = objc_class_host(cls);
    R32(c, host ? objc_to_guest(class_createInstance(host, A(c, 1))) : 0);
}

/* hashtable2.h: a small open table; count sits where the header's inline code expects it */

enum { NX_PROTO = 0, NX_COUNT = 4, NX_BUCKETS = 8, NX_DATA = 12, NX_INFO = 16 };

static uint32_t nx_hash(uint32_t table, uint32_t item)
{
    uint32_t proto = gr32(table + NX_PROTO), args[2] = {gr32(table + NX_INFO), item};
    return gr32(proto) ? (uint32_t)cpu_call(gr32(proto), args, 2) : item >> 4;
}
static int nx_equal(uint32_t table, uint32_t a, uint32_t b)
{
    uint32_t proto = gr32(table + NX_PROTO), args[3] = {gr32(table + NX_INFO), a, b};
    return a == b || (gr32(proto + 4) && (uint32_t)cpu_call(gr32(proto + 4), args, 3) != 0);
}
static void nx_free(uint32_t table, uint32_t item)
{
    uint32_t proto = gr32(table + NX_PROTO), args[2] = {gr32(table + NX_INFO), item};
    if (gr32(proto + 8)) cpu_call(gr32(proto + 8), args, 2);
}
/* an item and its presence flag take two words each */
static uint32_t nx_find(uint32_t table, uint32_t item)
{
    uint32_t n = gr32(table + NX_BUCKETS), data = gr32(table + NX_DATA);
    if (!n) return 0;
    for (uint32_t k = nx_hash(table, item) % n, left = n; left; k = (k + 1) % n, --left) {
        uint32_t slot = data + 8 * k;
        if (!gr32(slot + 4)) return slot;
        if (nx_equal(table, gr32(slot), item)) return slot;
    }
    return 0;
}
static void nx_grow(uint32_t table)
{
    uint32_t n = gr32(table + NX_BUCKETS), data = gr32(table + NX_DATA);
    gw32(table + NX_BUCKETS, 2 * n + 1);
    gw32(table + NX_DATA, gcalloc(2 * n + 1, 8));
    for (uint32_t k = 0; k < n; ++k)
        if (gr32(data + 8 * k + 4)) {
            uint32_t slot = nx_find(table, gr32(data + 8 * k));
            gw32(slot, gr32(data + 8 * k));
            gw32(slot + 4, 1);
        }
    gfree(data);
}
static uint32_t nx_insert(uint32_t table, uint32_t item, int replace)
{
    if (2 * (gr32(table + NX_COUNT) + 1) > gr32(table + NX_BUCKETS)) nx_grow(table);
    uint32_t slot = nx_find(table, item);
    if (gr32(slot + 4)) {
        uint32_t old = gr32(slot);
        if (replace) gw32(slot, item);
        return old;
    }
    gw32(slot, item);
    gw32(slot + 4, 1);
    gw32(table + NX_COUNT, gr32(table + NX_COUNT) + 1);
    return replace ? 0 : item;
}
static uint32_t nx_remove(uint32_t table, uint32_t item)
{
    uint32_t slot = nx_find(table, item), n = gr32(table + NX_BUCKETS), data = gr32(table + NX_DATA);
    if (!slot || !gr32(slot + 4)) return 0;
    uint32_t old = gr32(slot);
    gw32(slot + 4, 0);
    gw32(slot, 0);
    gw32(table + NX_COUNT, gr32(table + NX_COUNT) - 1);
    for (uint32_t k = ((slot - data) / 8 + 1) % n; gr32(data + 8 * k + 4); k = (k + 1) % n) {
        uint32_t moved = gr32(data + 8 * k);
        gw32(data + 8 * k + 4, 0);
        uint32_t to = nx_find(table, moved);
        gw32(to, moved);
        gw32(to + 4, 1);
    }
    return old;
}
static uint32_t nx_create(uint32_t proto, uint32_t capacity, uint32_t info)
{
    uint32_t table = gcalloc(1, 20), copy = gmemdup(g2h(proto), 16);
    gw32(table + NX_PROTO, copy);
    gw32(table + NX_BUCKETS, 2 * capacity + 1);
    gw32(table + NX_DATA, gcalloc(2 * capacity + 1, 8));
    gw32(table + NX_INFO, info);
    return table;
}
BRIDGE(b_NXCreateHashTable) { R32(c, nx_create(c->sp + 4, A(c, 4), A(c, 5))); }
static void nx_empty(uint32_t table)
{
    uint32_t n = gr32(table + NX_BUCKETS), data = gr32(table + NX_DATA);
    for (uint32_t k = 0; k < n; ++k)
        if (gr32(data + 8 * k + 4)) nx_free(table, gr32(data + 8 * k));
    memset(g2h(data), 0, 8 * n);
    gw32(table + NX_COUNT, 0);
}
BRIDGE(b_NXFreeHashTable)
{
    nx_empty(A(c, 0));
    gfree(gr32(A(c, 0) + NX_DATA));
    gfree(gr32(A(c, 0) + NX_PROTO));
    gfree(A(c, 0));
}
BRIDGE(b_NXEmptyHashTable) { nx_empty(A(c, 0)); }
BRIDGE(b_NXResetHashTable) { nx_empty(A(c, 0)); }
static uint32_t nx_copy(uint32_t from)
{
    uint32_t table = nx_create(gr32(from + NX_PROTO), gr32(from + NX_COUNT), gr32(from + NX_INFO));
    for (uint32_t k = 0; k < gr32(from + NX_BUCKETS); ++k)
        if (gr32(gr32(from + NX_DATA) + 8 * k + 4)) nx_insert(table, gr32(gr32(from + NX_DATA) + 8 * k), 1);
    return table;
}
BRIDGE(b_NXCopyHashTable) { R32(c, nx_copy(A(c, 0))); }
BRIDGE(b_NXCompareHashTables)
{
    uint32_t a = A(c, 0), b = A(c, 1);
    int same = a == b || gr32(a + NX_COUNT) == gr32(b + NX_COUNT);
    for (uint32_t k = 0; a != b && same && k < gr32(a + NX_BUCKETS); ++k) {
        uint32_t slot = gr32(a + NX_DATA) + 8 * k;
        if (gr32(slot + 4)) same = gr32(nx_find(b, gr32(slot)) + 4) != 0;
    }
    R32(c, (uint32_t)same);
}
BRIDGE(b_NXCountHashTable) { R32(c, gr32(A(c, 0) + NX_COUNT)); }
BRIDGE(b_NXHashMember) { uint32_t slot = nx_find(A(c, 0), A(c, 1)); R32(c, slot && gr32(slot + 4)); }
BRIDGE(b_NXHashGet) { uint32_t slot = nx_find(A(c, 0), A(c, 1)); R32(c, slot && gr32(slot + 4) ? gr32(slot) : 0); }
BRIDGE(b_NXHashInsert) { R32(c, nx_insert(A(c, 0), A(c, 1), 1)); }
BRIDGE(b_NXHashInsertIfAbsent) { R32(c, nx_insert(A(c, 0), A(c, 1), 0)); }
BRIDGE(b_NXHashRemove) { R32(c, nx_remove(A(c, 0), A(c, 1))); }
BRIDGE(b_NXInitHashState) { c->eax = gr32(A(c, 0) + NX_BUCKETS); c->edx = 0; }
BRIDGE(b_NXNextHashState)
{
    uint32_t table = A(c, 0), state = A(c, 1), k = gr32(state);
    while (k > 0) {
        uint32_t slot = gr32(table + NX_DATA) + 8 * --k;
        if (!gr32(slot + 4)) continue;
        gw32(A(c, 2), gr32(slot));
        gw32(state, k);
        R32(c, 1);
        return;
    }
    gw32(state, 0);
    R32(c, 0);
}
static uint32_t text_hash(const char *s)
{
    uint32_t hash = 0;
    if (!s) return 0;
    for (;;) {
        if (!*s) break;
        hash ^= (uint32_t)(uint8_t)*s++;
        if (!*s) break;
        hash ^= (uint32_t)(uint8_t)*s++ << 8;
        if (!*s) break;
        hash ^= (uint32_t)(uint8_t)*s++ << 16;
        if (!*s) break;
        hash ^= (uint32_t)(uint8_t)*s++ << 24;
    }
    return hash;
}
BRIDGE(b_NXPtrHash) { uint32_t p = A(c, 1); R32(c, (p >> 16) ^ p); }
BRIDGE(b_NXPtrIsEqual) { R32(c, A(c, 1) == A(c, 2)); }
BRIDGE(b_NXStrHash) { R32(c, text_hash(AS(c, 1))); }
BRIDGE(b_NXStrIsEqual)
{
    const char *a = AS(c, 1), *b = AS(c, 2);
    R32(c, a == b || (a && b && !strcmp(a, b)) || (!a && !*b) || (!b && a && !*a));
}
BRIDGE(b_NXReallyFree) { gfree(A(c, 1)); }

static uint32_t unique_text(const char *text, size_t length)
{
    static struct smap unique;
    char *copy = strndup(text, length);
    s32_rlock_lock(&objc_lock);
    uint32_t found = (uint32_t)(uintptr_t)smap_get(&unique, copy);
    if (!found) smap_put(&unique, copy, (void *)(uintptr_t)(found = gstrdup(copy)));
    s32_rlock_unlock(&objc_lock);
    free(copy);
    return found;
}
BRIDGE(b_NXUniqueString) { R32(c, AS(c, 0) ? unique_text(AS(c, 0), strlen(AS(c, 0))) : 0); }
BRIDGE(b_NXUniqueStringWithLength) { R32(c, unique_text(AS(c, 0), A(c, 1))); }
BRIDGE(b_NXCopyStringBuffer) { R32(c, gstrdup(AS(c, 0))); }

static void prototype(uint32_t address, const char *hash, const char *equal)
{
    gw32(address, bridge_lookup(hash));
    gw32(address + 4, bridge_lookup(equal));
    gw32(address + 8, bridge_lookup("_NXNoEffectFree"));
}
static void init_NXStrPrototype(uint32_t address) { prototype(address, "_NXStrHash", "_NXStrIsEqual"); }

BRIDGE(b_key_hash_pointer) { uint32_t p = gr32(A(c, 1)); R32(c, (p >> 16) ^ p); }
BRIDGE(b_key_hash_text) { R32(c, text_hash(gp(gr32(A(c, 1))))); }
BRIDGE(b_key_equal_pointer) { R32(c, gr32(A(c, 1)) == gr32(A(c, 2))); }
BRIDGE(b_key_equal_text) { R32(c, !strcmp(text_at(gr32(A(c, 1))), text_at(gr32(A(c, 2))))); }
static void init_NXPtrStructKeyPrototype(uint32_t address) { prototype(address, "_s32_key_hash_pointer", "_s32_key_equal_pointer"); }
static void init_NXStrStructKeyPrototype(uint32_t address) { prototype(address, "_s32_key_hash_text", "_s32_key_equal_text"); }

static const struct bridge_def defs[] = {
    BDATA("_NXStrPrototype", 16, init_NXStrPrototype),
    BDATA("_NXPtrStructKeyPrototype", 16, init_NXPtrStructKeyPrototype), BDATA("_NXStrStructKeyPrototype", 16, init_NXStrStructKeyPrototype),
    BFN("_s32_key_hash_pointer", b_key_hash_pointer), BFN("_s32_key_hash_text", b_key_hash_text),
    BFN("_s32_key_equal_pointer", b_key_equal_pointer), BFN("_s32_key_equal_text", b_key_equal_text),
#define D(name) BFN("_" #name, b_##name)
    D(class_copyIvarList), D(class_addIvar), D(class_getClassVariable), D(object_getIvar), D(object_setIvar),
    D(class_getIvarLayout), D(class_setIvarLayout), D(class_getWeakIvarLayout), D(class_setWeakIvarLayout),
    D(class_copyPropertyList), D(class_getProperty), D(property_getName), D(property_getAttributes),
    D(class_copyProtocolList), D(protocol_copyProtocolList), D(objc_copyProtocolList), D(protocol_conformsToProtocol), D(protocol_isEqual),
    D(protocol_copyMethodDescriptionList), D(protocol_getMethodDescription), D(protocol_copyPropertyList), D(protocol_copyPropertyList2), D(protocol_getProperty), D(class_addProtocol),
    D(class_addProperty), D(class_replaceProperty), D(objc_allocateProtocol), D(objc_registerProtocol), D(protocol_addMethodDescription), D(protocol_addProtocol),
    D(protocol_addProperty),
    D(method_getDescription), D(class_respondsToMethod), D(method_copyReturnType), D(method_copyArgumentType), D(method_getReturnType),
    D(method_getArgumentType), D(method_getSizeOfArguments), D(method_getArgumentInfo), D(method_invoke), D(method_invoke_stret),
    D(objc_msgSendv), D(objc_msgSendv_fpret), D(objc_msgSendv_stret), D(class_addMethods), D(class_removeMethods), D(class_nextMethodList),
    D(objc_allocateClassPair), D(objc_registerClassPair), D(objc_disposeClassPair), D(objc_duplicateClass), D(objc_addClass), D(class_setSuperclass),
    D(class_getImageName), D(objc_copyImageNames), D(objc_copyClassNamesForImage),
    D(object_copy), BFN("_object_copyFromZone", b_object_copy), BFN("_NSCopyObject", b_object_copy), D(object_dispose),
    D(object_realloc), BFN("_object_reallocFromZone", b_object_realloc),
    BFN("_class_createInstance", b_object_new), BFN("_class_createInstanceFromZone", b_object_new), BFN("_NSAllocateObject", b_object_new),
    BFN("_objc_allocate_object", b_object_new),
    BFN("_objc_collect", b_nothing), BFN("_objc_collecting_enabled", b_no), BFN("_objc_collectingEnabled", b_no), BFN("_objc_startCollectorThread", b_nothing),
    BFN("_objc_start_collector_thread", b_nothing), BFN("_objc_clear_stack", b_nothing), BFN("_objc_is_finalized", b_no),
    BFN("_objc_finalizeOnMainThread", b_nothing), BFN("_objc_setCollectionThreshold", b_nothing), BFN("_objc_setCollectionRatio", b_nothing),
    BFN("_objc_set_collection_threshold", b_nothing), BFN("_objc_set_collection_ratio", b_nothing),
    BFN("_objc_registerThreadWithCollector", b_nothing), BFN("_objc_unregisterThreadWithCollector", b_nothing),
    BFN("_objc_assertRegisteredThreadWithCollector", b_nothing), BFN("_objc_setMultithreaded", b_nothing),
    BFN("_objc_setFutureClass", b_nothing), BFN("_objc_getFutureClass", NULL), D(objc_getOrigClass), D(class_poseAs),
    BFN("_objc_loadModules", b_yes), BFN("_objc_loadModule", b_no), BFN("_objc_unloadModules", b_yes),
    D(objc_setForwardHandler), D(objc_setClassHandler), D(objc_setEnumerationMutationHandler),
    BFN("_objc_assign_strongCast", b_assign), BFN("_objc_assign_global", b_assign), BFN("_objc_assign_threadlocal", b_assign),
    BFN("_objc_assign_ivar", b_assign_ivar), BFN("_objc_assign_weak", b_assign), BFN("_objc_read_weak", b_read_weak),
    BFN("_objc_memmove_collectable", b_memmove_collectable),
    BFN("_objc_storeWeak", b_store_weak), BFN("_objc_storeWeakOrNil", b_store_weak), BFN("_objc_initWeak", b_store_weak),
    BFN("_objc_initWeakOrNil", b_store_weak), BFN("_objc_destroyWeak", b_destroy_weak),
    D(objc_loadWeakRetained), D(objc_copyWeak), D(objc_moveWeak),
    BFN("_objc_atomicCompareAndSwapPtr", b_swap_pointer), BFN("_objc_atomicCompareAndSwapPtrBarrier", b_swap_pointer),
    BFN("_objc_atomicCompareAndSwapGlobal", b_swap_pointer), BFN("_objc_atomicCompareAndSwapGlobalBarrier", b_swap_pointer),
    BFN("_objc_atomicCompareAndSwapInstanceVariable", b_swap_pointer), BFN("_objc_atomicCompareAndSwapInstanceVariableBarrier", b_swap_pointer),
    BFN("_objc_exception_get_functions", b_exception_functions), BFN("_objc_exception_set_functions", b_nothing),
    D(NXCreateHashTable), BFN("_NXCreateHashTableFromZone", b_NXCreateHashTable), D(NXFreeHashTable), D(NXEmptyHashTable), D(NXResetHashTable),
    D(NXCopyHashTable), D(NXCompareHashTables), D(NXCountHashTable), D(NXHashMember), D(NXHashGet), D(NXHashInsert), D(NXHashInsertIfAbsent),
    D(NXHashRemove), D(NXInitHashState), D(NXNextHashState), D(NXPtrHash), D(NXPtrIsEqual), D(NXStrHash), D(NXStrIsEqual),
    D(NXReallyFree), BFN("_NXNoEffectFree", b_nothing), D(NXUniqueString), BFN("_NXUniqueStringNoCopy", b_NXUniqueString), D(NXUniqueStringWithLength),
    D(NXCopyStringBuffer), BFN("_NXCopyStringBufferFromZone", b_NXCopyStringBuffer),
};

void objc_runtime_more_register(void)
{
    objc_layouts_register();
    cocoa_functions_register();
    Class meta = object_getClass([NSObject class]);
    class_replaceMethod(meta, @selector(poseAsClass:), class_getMethodImplementation(meta, @selector(s32_poseAsClass:)), "v@:#");
    static struct bridge_def ready[sizeof(defs) / sizeof(defs[0])];
    memcpy(ready, defs, sizeof(defs));
    for (unsigned k = 0; k < sizeof(defs) / sizeof(defs[0]); ++k)
        if (!ready[k].fn && !ready[k].data_size) ready[k].fn = bridge_function("_objc_getClass");
    bridge_register(ready, sizeof(ready) / sizeof(ready[0]));
}
