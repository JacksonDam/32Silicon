#include "ae_desc.h"
#include "bridge.h"
#include "cf.h"
#include "handles.h"
#include "ls_open.h"
#include "../log.h"

#include <CoreServices/CoreServices.h>
#include <limits.h>
#include <stdlib.h>
#include <unistd.h>

int s32_headless(void);
extern OSErr host_GetCurrentProcess(ProcessSerialNumber *) __asm("_GetCurrentProcess");

#pragma clang diagnostic ignored "-Wdeprecated-declarations"

static const uint32_t attribute_keys[] = {
    keyAddressAttr, keyOptionalKeywordAttr, keyTimeoutAttr, keyInteractLevelAttr, keyEventSourceAttr,
    keyMissedKeywordAttr, keyOriginalAddressAttr, keyAcceptTimeoutAttr, keyReplyRequestedAttr, keySenderEUIDAttr,
    keySenderEGIDAttr, keySenderUIDAttr, keySenderGIDAttr, keySenderPIDAttr, keySenderAuditTokenAttr,
    keyReplyPortAttr, 'subj', 'csig',
};

static int is_file(uint32_t type) { return type == typeFSRef || type == 'fss ' || type == typeAlias; }

static OSStatus to_host(const struct ae_record *r, AEDesc *out, int external);
static void copy_params(const struct ae_record *from, AEDesc *to);

static OSStatus put_items(const struct ae_record *r, AEDesc *out, int external)
{
    for (uint32_t k = 0; k < r->count; ++k) {
        AEDesc item = {typeNull, NULL};
        OSStatus err = to_host(r->items[k].value, &item, external);
        if (!err) err = r->kind == AE_LIST ? AEPutDesc(out, 0, &item) : AEPutParamDesc(out, r->items[k].key, &item);
        AEDisposeDesc(&item);
        if (err) return err;
    }
    return noErr;
}

static OSStatus to_host(const struct ae_record *r, AEDesc *out, int external)
{
    out->descriptorType = typeNull;
    out->dataHandle = NULL;
    if (!r) return noErr;
    if (r->kind == AE_DATA) {
        char path[PATH_MAX];
        if (external && is_file(r->type) && ae_file_path(r, path, sizeof(path))) {
            CFURLRef u = CFURLCreateFromFileSystemRepresentation(NULL, (const UInt8 *)path, (CFIndex)strlen(path), false);
            char text[PATH_MAX * 3];
            int ok = u && CFStringGetCString(CFURLGetString(u), text, sizeof(text), kCFStringEncodingUTF8);
            if (u) CFRelease(u);
            if (ok) return AECreateDesc(typeFileURL, text, (Size)strlen(text), out);
        }
        if (r->type == typeNull) return noErr;
        return AECreateDesc(r->type, r->data, (Size)r->size, out);
    }
    if (r->kind == AE_LIST) {
        OSStatus err = AECreateList(NULL, 0, false, out);
        if (!err) err = put_items(r, out, external);
        return err;
    }
    if (r->kind == AE_RECORD) {
        AEDesc rec = {typeNull, NULL};
        OSStatus err = AECreateList(NULL, 0, true, &rec);
        if (!err) err = put_items(r, &rec, external);
        if (!err && r->type != typeAERecord) {
            err = AECoerceDesc(&rec, r->type, out);
            AEDisposeDesc(&rec);
        } else {
            *out = rec;
        }
        return err;
    }
    const struct ae_record *address = NULL;
    for (uint32_t k = 0; k < r->nattrs; ++k)
        if (r->attrs[k].key == keyAddressAttr) address = r->attrs[k].value;
    AEDesc target = {typeNull, NULL};
    OSStatus err = to_host(address, &target, external);
    if (!err) err = AECreateAppleEvent(r->cls, r->id, &target, (int16_t)r->return_id, r->transaction, out);
    AEDisposeDesc(&target);
    if (err) return err;
    for (uint32_t k = 0; k < r->nattrs; ++k) {
        if (r->attrs[k].key == keyAddressAttr) continue;
        AEDesc a = {typeNull, NULL};
        if (to_host(r->attrs[k].value, &a, external) == noErr) AEPutAttributeDesc(out, r->attrs[k].key, &a);
        AEDisposeDesc(&a);
    }
    return put_items(r, out, external);
}

static struct ae_record *from_host(const AEDesc *d);

static struct ae_record *item_from_host(const AEDesc *d)
{
    struct ae_record *r = from_host(d);
    return r ? r : ae_new_data(typeNull, NULL, 0);
}

static void get_items(const AEDesc *d, struct ae_record *r)
{
    long n = 0;
    AECountItems(d, &n);
    for (long k = 1; k <= n; ++k) {
        AEKeyword key = 0;
        AEDesc item = {typeNull, NULL};
        if (AEGetNthDesc(d, k, typeWildCard, &key, &item)) continue;
        if (r->kind == AE_LIST) ae_put_nth(r, 0, item_from_host(&item));
        else ae_put_key(r, key, item_from_host(&item));
        AEDisposeDesc(&item);
    }
}

static uint32_t host_word(const AEDesc *d, AEKeyword key, DescType type)
{
    uint32_t v = 0;
    DescType got;
    Size size;
    AEGetAttributePtr(d, key, type, &got, &v, 4, &size);
    return v;
}

static struct ae_record *from_host(const AEDesc *d)
{
    if (!d || d->descriptorType == typeNull) return NULL;
    if (d->descriptorType == typeAppleEvent) {
        struct ae_record *e = ae_new_list(1);
        e->kind = AE_EVENT;
        e->type = typeAppleEvent;
        e->cls = host_word(d, keyEventClassAttr, typeType);
        e->id = host_word(d, keyEventIDAttr, typeType);
        e->return_id = (int32_t)host_word(d, keyReturnIDAttr, typeSInt32);
        e->transaction = (int32_t)host_word(d, keyTransactionIDAttr, typeSInt32);
        e->reply = e->cls == kCoreEventClass && e->id == kAEAnswer;
        for (size_t k = 0; k < sizeof(attribute_keys) / sizeof(attribute_keys[0]); ++k) {
            AEDesc a = {typeNull, NULL};
            if (AEGetAttributeDesc(d, attribute_keys[k], typeWildCard, &a) == noErr) {
                ae_set_attribute(e, attribute_keys[k], item_from_host(&a));
                AEDisposeDesc(&a);
            }
        }
        get_items(d, e);
        return e;
    }
    if (d->descriptorType == typeAEList) {
        struct ae_record *r = ae_new_list(0);
        get_items(d, r);
        return r;
    }
    if (AECheckIsRecord(d)) {
        struct ae_record *r = ae_new_list(1);
        r->type = d->descriptorType;
        get_items(d, r);
        return r;
    }
    Size n = AEGetDescDataSize(d);
    uint8_t *bytes = malloc(n > 0 ? (size_t)n : 1);
    if (n > 0) AEGetDescData(d, bytes, n);
    struct ae_record *r = ae_new_data(d->descriptorType, bytes, n > 0 ? (uint32_t)n : 0);
    free(bytes);
    return r;
}

static struct ae_record *guest_record(uint32_t desc, struct ae_record **made)
{
    *made = NULL;
    if (!desc) return NULL;
    struct ae_record *r = s32_ae_desc_record(desc);
    if (!r && gr32(desc) != typeNull) r = *made = ae_new_data(gr32(desc), NULL, 0);
    return r;
}

static OSStatus guest_to_host(uint32_t desc, AEDesc *out, int external)
{
    struct ae_record *made;
    const struct ae_record *r = guest_record(desc, &made);
    OSStatus err = to_host(r, out, external);
    ae_free_value(made);
    return err;
}

OSStatus s32_ae_to_host(uint32_t desc, AEDesc *out) { return guest_to_host(desc, out, 1); }

OSStatus s32_ae_to_host_raw(uint32_t desc, AEDesc *out) { return guest_to_host(desc, out, 0); }

void s32_ae_store_host(uint32_t desc, const AEDesc *d)
{
    if (!desc) return;
    if (!d || d->descriptorType == typeNull) ae_store_null(desc);
    else ae_store(desc, from_host(d));
}

void s32_ae_copy_params_to_host(uint32_t desc, AEDesc *to)
{
    struct ae_record *r = s32_ae_desc_record(desc);
    if (r) copy_params(r, to);
}

void ae_host_release(void *host)
{
    AEDesc *d = host;
    AEDisposeDesc(d);
    free(d);
}

struct text {
    char *bytes;
    size_t length, room;
};

static void add_bytes(struct text *t, const void *bytes, size_t length)
{
    if (t->length + length > t->room) {
        t->room = (t->length + length) * 2;
        t->bytes = realloc(t->bytes, t->room);
    }
    memcpy(t->bytes + t->length, bytes, length);
    t->length += length;
}

static void add_text(struct text *t, const char *s) { add_bytes(t, s, strlen(s)); }

static void add_quoted(struct text *t, const uint8_t *bytes, uint32_t length)
{
    add_text(t, "\"");
    for (uint32_t k = 0; k < length; ++k) {
        if (bytes[k] == '"') add_text(t, "\\");
        add_bytes(t, bytes + k, 1);
    }
    add_text(t, "\"");
}

static int printable_code(uint32_t code)
{
    for (int k = 0; k < 4; ++k) {
        uint8_t ch = (uint8_t)(code >> (8 * k));
        if (ch < 0x20 || ch > 0x7e) return 0;
    }
    return 1;
}

static void add_code(struct text *t, uint32_t code)
{
    char out[16];
    if (!printable_code(code)) {
        snprintf(out, sizeof(out), "0x%08x", code);
        add_text(t, out);
        return;
    }
    add_text(t, "'");
    for (int k = 0; k < 4; ++k) {
        char ch = (char)(code >> (24 - 8 * k));
        if (ch == '"') add_text(t, "\\");
        add_bytes(t, &ch, 1);
    }
    add_text(t, "'");
}

static void add_hex(struct text *t, const uint8_t *bytes, uint32_t length)
{
    add_text(t, "$");
    for (uint32_t k = 0; k < length; ++k) {
        char out[4];
        snprintf(out, sizeof(out), "%02X", bytes[k]);
        add_text(t, out);
    }
    add_text(t, "$");
}

static OSStatus print_data(struct text *t, const struct ae_record *r)
{
    char path[PATH_MAX];
    int found = is_file(r->type) && r->type != typeAlias && ae_file_path(r, path, sizeof(path));
    if (r->type && (!printable_code(r->type) || (r->type == typeBoolean && !r->size))) {
        add_code(t, r->type);
        add_text(t, "(");
        add_hex(t, r->data, r->size);
        add_text(t, ")");
        return noErr;
    }
    switch (r->type) {
    case typeNull:
    case 0: add_code(t, r->type); add_text(t, "()"); return noErr;
    case typeFSRef:
    case 'fss ':
    case typeFileURL:
    case typeUTF8Text:
    case typeProcessSerialNumber:
        add_code(t, r->type);
        add_text(t, "(");
        if (r->type == typeFileURL || r->type == typeUTF8Text) add_quoted(t, r->data, r->size);
        else if (found && r->type == typeFSRef) add_quoted(t, (const uint8_t *)path, (uint32_t)strlen(path));
        else if (found) add_text(t, path);
        else add_hex(t, r->data, r->size);
        add_text(t, ")");
        return noErr;
    case typeType:
        if (r->size != 4) break;
        uint32_t code;
        memcpy(&code, r->data, 4);
        add_code(t, code);
        return noErr;
    case typeUnicodeText: {
        CFStringRef string = CFStringCreateWithBytes(NULL, r->data, r->size & ~1u, kCFStringEncodingUTF16LE, false);
        CFIndex room = string ? CFStringGetMaximumSizeForEncoding(CFStringGetLength(string), kCFStringEncodingUTF8) : 0;
        CFIndex used = 0;
        uint8_t *utf8 = malloc((size_t)room + 1);
        if (string) {
            CFStringGetBytes(string, CFRangeMake(0, CFStringGetLength(string)), kCFStringEncodingUTF8, '?', false, utf8,
                             room, &used);
            CFRelease(string);
        }
        add_code(t, r->type);
        add_text(t, "(");
        add_quoted(t, utf8, (uint32_t)used);
        add_text(t, ")");
        free(utf8);
        return noErr;
    }
    default: break;
    }
    AEDesc d;
    Handle text = NULL;
    OSStatus err = to_host(r, &d, 0);
    if (!err) err = AEPrintDescToHandle(&d, &text);
    AEDisposeDesc(&d);
    if (!err) add_bytes(t, *text, strnlen(*text, (size_t)GetHandleSize(text)));
    if (text) DisposeHandle(text);
    return err;
}

static int quiet_attribute(uint32_t key)
{
    static const uint32_t more[] = {keyEventClassAttr, keyEventIDAttr, keyReturnIDAttr, keyTransactionIDAttr};
    if (key == 'subj' || key == 'csig') return 0;
    for (size_t k = 0; k < sizeof(attribute_keys) / sizeof(*attribute_keys); ++k)
        if (attribute_keys[k] == key) return 1;
    for (size_t k = 0; k < sizeof(more) / sizeof(*more); ++k)
        if (more[k] == key) return 1;
    return 0;
}

static int optional_key(const struct ae_record *event, uint32_t key)
{
    for (uint32_t k = 0; k < event->nattrs; ++k) {
        const struct ae_record *list = event->attrs[k].value;
        if (event->attrs[k].key != keyOptionalKeywordAttr || !list) continue;
        for (uint32_t j = 0; j < list->count; ++j) {
            const struct ae_record *v = list->items[j].value;
            if (v && v->size == 4 && !memcmp(v->data, &key, 4)) return 1;
        }
    }
    return 0;
}

static OSStatus print_record(struct text *t, const struct ae_record *r)
{
    static const struct ae_record nothing = {.type = typeNull};
    if (!r) r = &nothing;
    if (r->kind == AE_DATA) return print_data(t, r);
    if (r->kind == AE_EVENT) {
        add_code(t, r->cls);
        add_text(t, "\\");
        add_code(t, r->id);
    } else if (r->kind == AE_RECORD && r->type != typeAERecord) {
        add_code(t, r->type);
    }
    const char *separator = r->kind == AE_LIST ? "[ " : "{ ", *next = ", ";
    if (!r->count) add_text(t, separator);
    OSStatus err = noErr;
    for (uint32_t k = 0; k < r->count && !err; ++k, separator = next) {
        add_text(t, separator);
        if (r->kind == AE_EVENT && optional_key(r, r->items[k].key)) add_text(t, "~");
        if (r->kind != AE_LIST) {
            add_code(t, r->items[k].key);
            add_text(t, ":");
        }
        err = print_record(t, r->items[k].value);
    }
    for (uint32_t k = 0; r->kind == AE_EVENT && k < r->nattrs && !err; ++k) {
        if (quiet_attribute(r->attrs[k].key)) continue;
        if (separator == next) add_text(t, separator);
        separator = next;
        add_text(t, "&");
        add_code(t, r->attrs[k].key);
        add_text(t, ":");
        err = print_record(t, r->attrs[k].value);
    }
    add_text(t, r->kind == AE_LIST ? " ]" : " }");
    return err;
}

BRIDGE(b_AEPrintDescToHandle)
{
    uint32_t result = A(c, 1);
    if (!A(c, 0) || !result) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    struct ae_record *made;
    struct text t = {NULL, 0, 0};
    OSStatus err = print_record(&t, guest_record(A(c, 0), &made));
    ae_free_value(made);
    if (!err) {
        add_bytes(&t, "", 1);
        uint32_t h = s32_handle_new((uint32_t)t.length, 0);
        memcpy(g2h(gr32(h)), t.bytes, t.length);
        gw32(result, h);
    }
    free(t.bytes);
    R32(c, (uint32_t)err);
}

BRIDGE(b_AESizeOfFlattenedDesc)
{
    AEDesc d;
    Size n = 0;
    if (A(c, 0) && guest_to_host(A(c, 0), &d, 0) == noErr) {
        n = AESizeOfFlattenedDesc(&d);
        AEDisposeDesc(&d);
    }
    R32(c, (uint32_t)(int32_t)n);
}

uint32_t ae_size(const struct ae_record *r)
{
    if (r->kind == AE_DATA) return r->size;
    AEDesc d = {typeNull, NULL};
    uint32_t size = to_host(r, &d, 0) == noErr ? (uint32_t)AESizeOfFlattenedDesc(&d) : 0;
    AEDisposeDesc(&d);
    return size;
}

BRIDGE(b_AEFlattenDesc)
{
    int32_t size = (int32_t)A(c, 2);
    if (!A(c, 0) || (size > 0 && !A(c, 1))) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    AEDesc d;
    Size actual = 0;
    OSStatus err = guest_to_host(A(c, 0), &d, 0);
    if (!err) err = AEFlattenDesc(&d, (Ptr)AP(c, 1), size, &actual);
    AEDisposeDesc(&d);
    if (A(c, 3)) gw32(A(c, 3), (uint32_t)(int32_t)actual);
    R32(c, (uint32_t)err);
}

BRIDGE(b_AECompareDesc)
{
    AEDesc one = {typeNull, NULL}, two = {typeNull, NULL};
    Boolean same = false;
    OSStatus err = A(c, 0) && A(c, 1) && A(c, 2) ? guest_to_host(A(c, 0), &one, 0) : paramErr;
    if (!err) err = guest_to_host(A(c, 1), &two, 0);
    if (!err) err = AECompareDesc(&one, &two, &same);
    AEDisposeDesc(&one);
    AEDisposeDesc(&two);
    if (A(c, 2)) gw8(A(c, 2), same);
    R32(c, (uint32_t)err);
}

BRIDGE(b_AEUnflattenDesc)
{
    uint32_t out = A(c, 1);
    if (!A(c, 0) || !out) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    AEDesc d = {typeNull, NULL};
    OSStatus err = AEUnflattenDesc(AP(c, 0), &d);
    if (err) ae_store_null(out);
    else ae_store(out, from_host(&d));
    AEDisposeDesc(&d);
    R32(c, (uint32_t)err);
}

struct build_args {
    uint32_t at;
    AEDesc descs[32];
    int ndescs;
};

static uint32_t arg32(struct build_args *a)
{
    uint32_t v = gr32(a->at);
    a->at += 4;
    return v;
}

static uint64_t arg64(struct build_args *a)
{
    uint64_t lo = arg32(a), hi = arg32(a);
    return lo | hi << 32;
}

struct rewrite {
    char *text;
    uint32_t *map;
    size_t len, cap;
};

static void emit(struct rewrite *w, const void *bytes, size_t n, uint32_t at)
{
    if (w->len + n + 1 > w->cap) {
        w->cap = (w->len + n + 1) * 2;
        w->text = realloc(w->text, w->cap);
        w->map = realloc(w->map, w->cap * sizeof(*w->map));
    }
    for (size_t k = 0; k < n; ++k) {
        w->text[w->len] = ((const char *)bytes)[k];
        w->map[w->len++] = at;
    }
    w->text[w->len] = 0;
}

static void emit_hex(struct rewrite *w, const uint8_t *bytes, size_t n, uint32_t at)
{
    static const char digits[] = "0123456789ABCDEF";
    emit(w, "$", 1, at);
    for (size_t k = 0; k < n; ++k) {
        char pair[2] = {digits[bytes[k] >> 4], digits[bytes[k] & 15]};
        emit(w, pair, 2, at);
    }
    emit(w, "$", 1, at);
}

static int special_char(uint8_t ch)
{
    return ch <= ' ' || strchr(",:[]{}()'\"$@", ch) || ch == 0xC7 || ch == 0xC8 || ch == 0xD2 || ch == 0xD3 ||
           ch == 0xC2 || ch == 0xE2;
}

static void emit_data(struct rewrite *w, struct build_args *a, uint32_t type, uint32_t at)
{
    uint8_t small[8];
    switch (type) {
    case typeSInt16:
    case typeUInt16: {
        uint16_t v = (uint16_t)arg32(a);
        memcpy(small, &v, 2);
        emit_hex(w, small, 2, at);
        return;
    }
    case typeSInt32:
    case typeUInt32:
    case typeEnumerated:
    case typeType: {
        uint32_t v = arg32(a);
        memcpy(small, &v, 4);
        emit_hex(w, small, 4, at);
        return;
    }
    case typeBoolean:
        small[0] = (uint8_t)arg32(a);
        emit_hex(w, small, 1, at);
        return;
    case typeSInt64:
    case typeUInt64: {
        uint64_t v = arg64(a);
        memcpy(small, &v, 8);
        emit_hex(w, small, 8, at);
        return;
    }
    case typeIEEE32BitFloatingPoint: {
        uint64_t bits = arg64(a);
        double v;
        memcpy(&v, &bits, 8);
        float f = (float)v;
        memcpy(small, &f, 4);
        emit_hex(w, small, 4, at);
        return;
    }
    case typeIEEE64BitFloatingPoint:
    case 'exte': {
        uint64_t bits = arg64(a);
        memcpy(small, &bits, 8);
        emit_hex(w, small, 8, at);
        return;
    }
    case typeChar: {
        uint32_t p = arg32(a);
        const char *s = p ? (const char *)g2h(p) : "";
        emit_hex(w, (const uint8_t *)s, strlen(s), at);
        return;
    }
    }
    int32_t n = (int32_t)arg32(a);
    uint32_t p = arg32(a);
    emit_hex(w, p && n > 0 ? g2h(p) : (const uint8_t *)"", p && n > 0 ? (size_t)n : 0, at);
}

static int string_end(const uint8_t *s, size_t n, size_t k, int utf8)
{
    if (utf8) return k + 2 < n && s[k] == 0xE2 && s[k + 1] == 0x80 && s[k + 2] == 0x9D ? 3 : 0;
    return s[k] == 0xD3 ? 1 : 0;
}

static void build_format(const char *format, struct build_args *a, struct rewrite *w)
{
    const uint8_t *s = (const uint8_t *)format;
    size_t n = strlen(format), k = 0;
    uint32_t type = 0, paren_type = 0;
    int after_type = 0, fresh = 0;
    while (k < n) {
        uint8_t ch = s[k];
        uint32_t at = (uint32_t)k;
        if (ch <= ' ') {
            emit(w, s + k++, 1, at);
            continue;
        }
        if (ch == '\'') {
            size_t e = k + 1;
            while (e < n && s[e] != '\'') ++e;
            char code[4] = {' ', ' ', ' ', ' '};
            memcpy(code, s + k + 1, e - k - 1 < 4 ? e - k - 1 : 4);
            type = (uint32_t)(uint8_t)code[0] << 24 | (uint32_t)(uint8_t)code[1] << 16 | (uint32_t)(uint8_t)code[2] << 8 |
                   (uint8_t)code[3];
            if (e < n) ++e;
            emit(w, s + k, e - k, at);
            k = e;
            after_type = 1;
            fresh = 0;
            continue;
        }
        if (ch == '"') {
            size_t e = k + 1;
            while (e < n && s[e] != '"') e += s[e] == '\\' && e + 1 < n ? 2 : 1;
            if (e < n) ++e;
            emit(w, s + k, e - k, at);
            k = e;
            after_type = fresh = 0;
            continue;
        }
        int utf8_quote = k + 2 < n && ch == 0xE2 && s[k + 1] == 0x80 && s[k + 2] == 0x9C;
        if (ch == 0xD2 || utf8_quote) {
            emit(w, "\"", 1, at);
            k += utf8_quote ? 3 : 1;
            int end = 0;
            while (k < n && !(end = string_end(s, n, k, utf8_quote))) {
                if (s[k] == '"' || s[k] == '\\') emit(w, "\\", 1, (uint32_t)k);
                emit(w, s + k, 1, (uint32_t)k);
                ++k;
            }
            if (end) {
                emit(w, "\"", 1, (uint32_t)k);
                k += (size_t)end;
            }
            after_type = fresh = 0;
            continue;
        }
        int utf8_hex = k + 1 < n && ch == 0xC2 && s[k + 1] == 0xAB;
        if (ch == '$' || ch == 0xC7 || utf8_hex) {
            emit(w, "$", 1, at);
            k += utf8_hex ? 2 : 1;
            while (k < n && s[k] != '$' && s[k] != 0xC8 && !(k + 1 < n && s[k] == 0xC2 && s[k + 1] == 0xBB))
                emit(w, s + k, 1, (uint32_t)k), ++k;
            if (k < n) {
                emit(w, "$", 1, (uint32_t)k);
                k += s[k] == 0xC2 ? 2 : 1;
            }
            after_type = fresh = 0;
            continue;
        }
        if (ch == '(') {
            paren_type = after_type ? type : 0;
            fresh = 1;
            after_type = 0;
            emit(w, s + k++, 1, at);
            continue;
        }
        if (ch == '@') {
            int twice = k + 1 < n && s[k + 1] == '@';
            if (fresh && paren_type && !twice) {
                emit_data(w, a, paren_type, at);
            } else if (fresh && paren_type && twice) {
                uint32_t h = arg32(a), master = h ? gr32(h) : 0;
                uint32_t size = master ? s32_handle_size(h) : 0;
                emit_hex(w, master ? g2h(master) : (const uint8_t *)"", size, at);
            } else if (!twice) {
                uint32_t desc = arg32(a);
                if (a->ndescs < 32) guest_to_host(desc, &a->descs[a->ndescs++], 0);
                emit(w, "@", 1, at);
            } else {
                emit(w, "@", 1, at);
                emit(w, "@", 1, at + 1);
            }
            k += twice ? 2 : 1;
            after_type = fresh = 0;
            continue;
        }
        if (!special_char(ch)) {
            size_t e = k;
            while (e < n && !special_char(s[e])) ++e;
            int number = ch == '-' || (ch >= '0' && ch <= '9');
            if (!number) {
                char code[4] = {' ', ' ', ' ', ' '};
                memcpy(code, s + k, e - k < 4 ? e - k : 4);
                type = (uint32_t)(uint8_t)code[0] << 24 | (uint32_t)(uint8_t)code[1] << 16 |
                       (uint32_t)(uint8_t)code[2] << 8 | (uint8_t)code[3];
            }
            emit(w, s + k, e - k, at);
            k = e;
            after_type = !number;
            fresh = 0;
            continue;
        }
        emit(w, s + k++, 1, at);
        after_type = fresh = 0;
    }
    if (!w->text) emit(w, "", 0, 0);
}

typedef OSStatus (*build_fn)(AEDesc *, AEBuildError *, const char *, ...);

static OSStatus host_build(int params, AEDesc *d, AEBuildError *error, const char *format, uint32_t args)
{
    struct build_args a = {.at = args};
    struct rewrite w = {0};
    build_format(format, &a, &w);
    void *p[32] = {0};
    for (int k = 0; k < a.ndescs; ++k) p[k] = &a.descs[k];
    build_fn fn = params ? (build_fn)AEBuildParameters : (build_fn)AEBuildDesc;
    AEBuildError e = {0, 0};
    OSStatus err = fn(d, &e, w.text, p[0], p[1], p[2], p[3], p[4], p[5], p[6], p[7], p[8], p[9], p[10], p[11], p[12],
                      p[13], p[14], p[15], p[16], p[17], p[18], p[19], p[20], p[21], p[22], p[23], p[24], p[25], p[26],
                      p[27], p[28], p[29], p[30], p[31]);
    if (error) {
        error->fError = e.fError;
        error->fErrorPos = e.fErrorPos < w.len ? w.map[e.fErrorPos] : e.fErrorPos - (UInt32)w.len + (UInt32)strlen(format);
    }
    for (int k = 0; k < a.ndescs; ++k) AEDisposeDesc(&a.descs[k]);
    free(w.text);
    free(w.map);
    return err;
}

static void store_error(uint32_t guest, const AEBuildError *e)
{
    if (!guest) return;
    gw32(guest, e->fError);
    gw32(guest + 4, e->fErrorPos);
}

static int32_t build_desc(uint32_t dst, uint32_t error, uint32_t format, uint32_t args)
{
    AEBuildError e = {0, 0};
    AEDesc d = {typeNull, NULL};
    if (!dst || !format) return paramErr;
    OSStatus err = host_build(0, &d, &e, (const char *)g2h(format), args);
    store_error(error, &e);
    if (err) ae_store_null(dst);
    else ae_store(dst, from_host(&d));
    AEDisposeDesc(&d);
    return err;
}

static int32_t build_params(uint32_t event, uint32_t error, uint32_t format, uint32_t args)
{
    struct ae_record *e = s32_ae_desc_record(event);
    if (!e || !format) return e ? paramErr : errAEWrongDataType;
    AEDesc d = {typeNull, NULL};
    AEBuildError be = {0, 0};
    OSStatus err = to_host(e, &d, 0);
    if (!err) err = host_build(e->kind == AE_EVENT, &d, &be, (const char *)g2h(format), args);
    store_error(error, &be);
    if (err) {
        AEDisposeDesc(&d);
        ae_dispose(event);
        return err;
    }
    long n = 0;
    AECountItems(&d, &n);
    for (long k = 1; k <= n; ++k) {
        AEKeyword key = 0;
        AEDesc item = {typeNull, NULL};
        if (AEGetNthDesc(&d, k, typeWildCard, &key, &item)) continue;
        ae_put_key(e, key, item_from_host(&item));
        AEDisposeDesc(&item);
    }
    AEDisposeDesc(&d);
    return noErr;
}

static int32_t build_event(struct gcall *c, uint32_t args)
{
    uint32_t out = A(c, 7);
    if (!out) return paramErr;
    s32_ae_event_new(out, A(c, 0), A(c, 1), 0);
    struct ae_record *e = s32_ae_desc_record(out);
    int16_t return_id = (int16_t)A(c, 5);
    if (return_id != kAutoGenerateReturnID) e->return_id = return_id;
    e->transaction = (int32_t)A(c, 6);
    int32_t size = (int32_t)A(c, 4);
    if (A(c, 2) != typeNull || size > 0)
        ae_set_attribute(e, keyAddressAttr, ae_new_data(A(c, 2), AP(c, 3), size > 0 ? (uint32_t)size : 0));
    return build_params(out, A(c, 8), A(c, 9), args);
}

BRIDGE(b_AEBuildDesc) { R32(c, (uint32_t)build_desc(A(c, 0), A(c, 1), A(c, 2), c->sp + 16)); }
BRIDGE(b_vAEBuildDesc) { R32(c, (uint32_t)build_desc(A(c, 0), A(c, 1), A(c, 2), A(c, 3))); }
BRIDGE(b_AEBuildParameters) { R32(c, (uint32_t)build_params(A(c, 0), A(c, 1), A(c, 2), c->sp + 16)); }
BRIDGE(b_vAEBuildParameters) { R32(c, (uint32_t)build_params(A(c, 0), A(c, 1), A(c, 2), A(c, 3))); }
BRIDGE(b_AEBuildAppleEvent) { R32(c, (uint32_t)build_event(c, c->sp + 44)); }
BRIDGE(b_vAEBuildAppleEvent) { R32(c, (uint32_t)build_event(c, A(c, 10))); }

int ae_target(const struct ae_record *e)
{
    const struct ae_record *a = NULL;
    for (uint32_t k = 0; k < e->nattrs; ++k)
        if (e->attrs[k].key == keyAddressAttr) a = e->attrs[k].value;
    if (!a || a->type == typeNull || a->kind != AE_DATA) return AE_TARGET_NONE;
    uint32_t w[2] = {0, 0};
    memcpy(w, a->data, a->size < 8 ? a->size : 8);
    if (a->type == typeProcessSerialNumber && a->size >= 8) {
        ProcessSerialNumber me;
        if (w[0] == 0 && w[1] == 2) return AE_TARGET_CURRENT;
        if (host_GetCurrentProcess(&me) == noErr && w[0] == me.highLongOfPSN && w[1] == me.lowLongOfPSN) return AE_TARGET_SELF;
    }
    if (a->type == typeKernelProcessID && a->size >= 4 && (pid_t)w[0] == getpid()) return AE_TARGET_SELF;
    CFBundleRef main = cf_main_bundle();
    if (a->type == typeApplicationBundleID) {
        CFStringRef id = main ? CFBundleGetIdentifier(main) : NULL;
        char text[256];
        if (id && CFStringGetCString(id, text, sizeof(text), kCFStringEncodingUTF8) && strlen(text) == a->size &&
            !memcmp(text, a->data, a->size))
            return AE_TARGET_SELF;
    }
    if (a->type == typeApplSignature && a->size >= 4 && main) {
        UInt32 type = 0, creator = 0;
        CFBundleGetPackageInfo(main, &type, &creator);
        if (creator == w[0] && creator != kUnknownType) return AE_TARGET_SELF;
    }
    return AE_TARGET_OTHER;
}

static OSStatus send_host(AEDesc *event, uint32_t reply, int32_t mode, int32_t timeout)
{
    AEDesc answer = {typeNull, NULL};
    OSStatus err = AESendMessage(event, reply ? &answer : NULL, mode, timeout);
    if (reply) {
        if (answer.descriptorType == typeNull) ae_store_null(reply);
        else ae_store(reply, from_host(&answer));
    }
    AEDisposeDesc(&answer);
    return err;
}

static void copy_params(const struct ae_record *from, AEDesc *to)
{
    for (uint32_t k = 0; k < from->count; ++k) {
        AEDesc item = {typeNull, NULL};
        if (to_host(from->items[k].value, &item, 1) == noErr) AEPutParamDesc(to, from->items[k].key, &item);
        AEDisposeDesc(&item);
    }
}

static OSStatus open_documents(const struct ae_record *e, const AppleEvent *h)
{
    ProcessSerialNumber number;
    if (!e || e->cls != kCoreEventClass || e->id != kAEOpenDocuments ||
        AEGetAttributePtr(h, keyAddressAttr, typeProcessSerialNumber, NULL, &number, sizeof(number), NULL) || number.highLongOfPSN)
        return procNotFound;
    return s32_open_documents(number.lowLongOfPSN, h);
}

int32_t ae_send_out(uint32_t event, uint32_t reply, int32_t mode, int32_t timeout)
{
    struct ae_record *e = s32_ae_desc_record(event);
    AEDesc h = {typeNull, NULL}, target = {typeNull, NULL};
    OSStatus err = to_host(e, &h, 1);
    if (reply) ae_store_null(reply);
    OSStatus opened = err ? procNotFound : open_documents(e, &h);
    if (opened != procNotFound) {
        AEDisposeDesc(&h);
        return opened;
    }
    if (!err && AEGetAttributeDesc(&h, keyAddressAttr, typeWildCard, &target) == noErr) {
        OSStatus running = AEDeterminePermissionToAutomateTarget(&target, typeWildCard, typeWildCard, false);
        if (running == procNotFound) err = procNotFound;
        AEDisposeDesc(&target);
    }
    if (!err && !s32_headless()) err = send_host(&h, reply, mode, timeout);
    AEDisposeDesc(&h);
    return err;
}

BRIDGE(b_AESendMessage)
{
    uint32_t event = A(c, 0), reply = A(c, 1);
    int32_t mode = (int32_t)A(c, 2), timeout = (int32_t)A(c, 3);
    struct ae_record *e = s32_ae_desc_record(event);
    if (!e || e->kind != AE_EVENT) {
        if (reply) ae_store_null(reply);
        R32(c, (uint32_t)errAENotAppleEvent);
        return;
    }
    if (e->host) {
        AEDesc *h = e->host;
        copy_params(e, h);
        R32(c, (uint32_t)send_host(h, reply, mode, timeout));
        return;
    }
    int target = ae_target(e);
    if (target != AE_TARGET_CURRENT && target != AE_TARGET_SELF && target != AE_TARGET_NONE) {
        AEDesc h = {typeNull, NULL};
        OSStatus err = to_host(e, &h, 1);
        if (!err) err = send_host(&h, reply, mode, timeout);
        else if (reply) ae_store_null(reply);
        AEDisposeDesc(&h);
        R32(c, (uint32_t)err);
        return;
    }
    int keep = reply && (mode & kAEWaitReply);
    uint32_t answer = keep ? reply : gcalloc(1, 8);
    if (reply && !keep) ae_store_null(reply);
    s32_ae_event_new(answer, kCoreEventClass, kAEAnswer, 1);
    int32_t status = carbon_ae_dispatch(event, answer);
    struct ae_record *r = s32_ae_desc_record(answer);
    if (r) r->status = 0;
    if (!keep) {
        ae_dispose(answer);
        gfree(answer);
    }
    R32(c, (uint32_t)status);
}

static void keep_host(struct ae_record *r, AEDesc *d)
{
    if (!r) {
        AEDisposeDesc(d);
        return;
    }
    AEDesc *kept = malloc(sizeof(*kept));
    *kept = *d;
    r->host = kept;
}

BRIDGE(b_AEDecodeMessage)
{
    uint32_t event = A(c, 1), reply = A(c, 2);
    if (!A(c, 0) || !event) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    AEDesc e = {typeNull, NULL}, r = {typeNull, NULL};
    OSStatus err = AEDecodeMessage(AP(c, 0), &e, reply ? &r : NULL);
    if (err) {
        ae_store_null(event);
        if (reply) ae_store_null(reply);
        R32(c, (uint32_t)err);
        return;
    }
    ae_store(event, from_host(&e));
    AEDisposeDesc(&e);
    if (reply) {
        struct ae_record *g = from_host(&r);
        keep_host(g, &r);
        ae_store(reply, g);
    }
    R32(c, noErr);
}

BRIDGE(b_AEProcessMessage)
{
    if (!A(c, 0)) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    AEDesc e = {typeNull, NULL}, r = {typeNull, NULL};
    OSStatus err = AEDecodeMessage(AP(c, 0), &e, &r);
    if (err) {
        R32(c, (uint32_t)err);
        return;
    }
    uint32_t event = gcalloc(1, 8), reply = gcalloc(1, 8);
    ae_store(event, from_host(&e));
    ae_store(reply, from_host(&r));
    int32_t status = carbon_ae_dispatch(event, reply);
    struct ae_record *answer = s32_ae_desc_record(reply);
    if (r.descriptorType != typeNull) {
        if (answer) copy_params(answer, &r);
        if (status && status != errAEEventNotHandled) {
            SInt32 code = status;
            AEPutParamPtr(&r, keyErrorNumber, typeSInt32, &code, 4);
        }
        AESendMessage(&r, NULL, kAENoReply, kAEDefaultTimeout);
    }
    ae_dispose(event);
    ae_dispose(reply);
    gfree(event);
    gfree(reply);
    AEDisposeDesc(&e);
    AEDisposeDesc(&r);
    R32(c, (uint32_t)status);
}

struct resolver {
    uint32_t magic;
    AERemoteProcessResolverRef host;
    uint32_t handle, callback, info, release;
};

enum { RESOLVER_MAGIC = 0x52505252 };

static struct resolver *resolver_of(uint32_t ref)
{
    struct resolver *r = ref && handle_is(ref) ? handle_host(ref) : NULL;
    return r && r->magic == RESOLVER_MAGIC ? r : NULL;
}

BRIDGE(b_AECreateRemoteProcessResolver)
{
    CFURLRef url = (CFURLRef)s32_cf_from_guest(A(c, 1));
    AERemoteProcessResolverRef host = url ? AECreateRemoteProcessResolver(NULL, url) : NULL;
    if (!host) {
        R32(c, 0);
        return;
    }
    struct resolver *r = calloc(1, sizeof(*r));
    r->magic = RESOLVER_MAGIC;
    r->host = host;
    r->handle = handle_for_opaque(r);
    R32(c, r->handle);
}

BRIDGE(b_AEDisposeRemoteProcessResolver)
{
    struct resolver *r = resolver_of(A(c, 0));
    if (!r) return;
    AEDisposeRemoteProcessResolver(r->host);
    if (r->release) {
        uint32_t args[1] = {r->info};
        cpu_call(r->release, args, 1);
    }
    r->magic = 0;
    handle_drop(r->handle);
    free(r);
}

BRIDGE(b_AERemoteProcessResolverGetProcesses)
{
    struct resolver *r = resolver_of(A(c, 0));
    CFStreamError e = {0, 0};
    CFArrayRef list = r ? AERemoteProcessResolverGetProcesses(r->host, &e) : NULL;
    if (A(c, 1)) {
        gw32(A(c, 1), (uint32_t)(int32_t)e.domain);
        gw32(A(c, 1) + 4, (uint32_t)e.error);
    }
    R32(c, s32_cf_to_guest(list));
}

static void resolver_done(AERemoteProcessResolverRef ref, void *info)
{
    struct resolver *r = info;
    if (!r || r->magic != RESOLVER_MAGIC || !r->callback) return;
    uint32_t args[2] = {r->handle, r->info};
    cpu_call(r->callback, args, 2);
}

BRIDGE(b_AERemoteProcessResolverScheduleWithRunLoop)
{
    struct resolver *r = resolver_of(A(c, 0));
    CFRunLoopRef loop = (CFRunLoopRef)s32_cf_from_guest(A(c, 1));
    CFStringRef mode = (CFStringRef)s32_cf_from_guest(A(c, 2));
    if (!r || !loop || !mode) return;
    uint32_t ctx = A(c, 4);
    r->callback = A(c, 3);
    r->info = ctx ? gr32(ctx + 4) : 0;
    uint32_t retain = ctx ? gr32(ctx + 8) : 0;
    r->release = ctx ? gr32(ctx + 12) : 0;
    if (retain) {
        uint32_t args[1] = {r->info};
        r->info = (uint32_t)cpu_call(retain, args, 1);
    }
    AERemoteProcessResolverContext host = {0, r, NULL, NULL, NULL};
    AERemoteProcessResolverScheduleWithRunLoop(r->host, loop, mode, resolver_done, &host);
}

static const struct bridge_def defs[] = {
    BFN("_AEPrintDescToHandle", b_AEPrintDescToHandle),
    BFN("_AESizeOfFlattenedDesc", b_AESizeOfFlattenedDesc),
    BFN("_AEFlattenDesc", b_AEFlattenDesc),
    BFN("_AECompareDesc", b_AECompareDesc),
    BFN("_AEUnflattenDesc", b_AEUnflattenDesc),
    BFN("_AEBuildDesc", b_AEBuildDesc),
    BFN("_vAEBuildDesc", b_vAEBuildDesc),
    BFN("_AEBuildParameters", b_AEBuildParameters),
    BFN("_vAEBuildParameters", b_vAEBuildParameters),
    BFN("_AEBuildAppleEvent", b_AEBuildAppleEvent),
    BFN("_vAEBuildAppleEvent", b_vAEBuildAppleEvent),
    BFN("_AESendMessage", b_AESendMessage),
    BFN("_AEDecodeMessage", b_AEDecodeMessage),
    BFN("_AEProcessMessage", b_AEProcessMessage),
    BFN("_AECreateRemoteProcessResolver", b_AECreateRemoteProcessResolver),
    BFN("_AEDisposeRemoteProcessResolver", b_AEDisposeRemoteProcessResolver),
    BFN("_AERemoteProcessResolverGetProcesses", b_AERemoteProcessResolverGetProcesses),
    BFN("_AERemoteProcessResolverScheduleWithRunLoop", b_AERemoteProcessResolverScheduleWithRunLoop),
};

void ae_host_register(void)
{
    bridge_register(defs, sizeof(defs) / sizeof(defs[0]));
}
