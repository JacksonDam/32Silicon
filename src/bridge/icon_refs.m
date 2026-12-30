#pragma clang diagnostic ignored "-Wdeprecated-declarations"
#import "carbon_ui.h"
#include "carbon_files.h"
#include "icon_internal.h"
#include "qd_internal.h"

#include <math.h>
#include <pthread.h>
#include <stdlib.h>

enum { REF_DATA, REF_HOST, REF_COMPOSITE, REF_DESKTOP };
enum { EMULATED_VOLUME = -100, ON_SYSTEM_DISK = -32768 };

struct iref {
    uint32_t handle;
    int count, holds;
    int kind;
    uint8_t *family;
    uint32_t size;
    IconRef host;
    uint32_t creator, type;
    struct iref *override;
    struct iref *parts[2];
    struct variant {
        uint32_t type;
        struct iref *ref;
    } *variants;
    int nvariants;
    uint8_t *derived;
    uint32_t derived_size;
};

struct key {
    uint32_t creator, type;
    struct iref *ref;
};

static pthread_mutex_t lock = PTHREAD_RECURSIVE_MUTEX_INITIALIZER;
static CFMutableDictionaryRef live;
static struct key *registry, *desktop;
static int nregistry, ndesktop;
static int custom_disabled;

static uint32_t guest(const char *name, const uint32_t *args, unsigned n) { return qt_toolbox(name, args, n); }

static struct iref *ref_of(uint32_t value)
{
    if (!value || !live) return NULL;
    struct iref *r = (struct iref *)CFDictionaryGetValue(live, (const void *)(uintptr_t)value);
    return r && r->count > 0 ? r : NULL;
}

static struct iref *new_ref(int kind)
{
    struct iref *r = calloc(1, sizeof(*r));
    if (!r) return NULL;
    if (!live) live = CFDictionaryCreateMutable(NULL, 0, NULL, NULL);
    r->kind = kind;
    r->count = 1;
    r->handle = handle_for_opaque(r);
    CFDictionarySetValue(live, (const void *)(uintptr_t)r->handle, r);
    return r;
}

static void release(struct iref *r);
static void unhold(struct iref *r);

static void drop_key(struct key **list, int *n, struct iref *r)
{
    for (int k = 0; k < *n; ++k)
        if ((*list)[k].ref == r) {
            (*list)[k] = (*list)[--*n];
            return;
        }
}

static void destroy(struct iref *r)
{
    CFDictionaryRemoveValue(live, (const void *)(uintptr_t)r->handle);
    drop_key(&desktop, &ndesktop, r);
    drop_key(&registry, &nregistry, r);
    if (r->host) ReleaseIconRef(r->host);
    r->host = NULL;
    struct iref *gone[3] = {r->override, r->parts[0], r->parts[1]};
    r->override = r->parts[0] = r->parts[1] = NULL;
    for (int k = 0; k < 3; ++k)
        if (gone[k]) release(gone[k]);
    for (int k = 0; k < r->nvariants; ++k) unhold(r->variants[k].ref);
    free(r->variants);
    r->variants = NULL;
    r->nvariants = 0;
    free(r->family);
    free(r->derived);
    r->family = r->derived = NULL;
}

static void release(struct iref *r)
{
    if (!r) return;
    if (r->count > 0) --r->count;
    if (!r->count && !r->holds) destroy(r);
}

static void unhold(struct iref *r)
{
    if (!--r->holds && !r->count) destroy(r);
}

static void acquire(struct iref *r)
{
    if (r) ++r->count;
}

static struct iref *find_key(struct key *list, int n, uint32_t creator, uint32_t type)
{
    struct iref *unused = NULL;
    for (int k = 0; k < n; ++k) {
        if (list[k].creator != creator || list[k].type != type) continue;
        if (list[k].ref->count > 0) return list[k].ref;
        unused = list[k].ref;
    }
    return unused;
}

static void add_key(struct key **list, int *n, uint32_t creator, uint32_t type, struct iref *r)
{
    struct key *bigger = realloc(*list, sizeof(**list) * (size_t)(*n + 1));
    if (!bigger) return;
    *list = bigger;
    (*list)[(*n)++] = (struct key){creator, type, r};
}

static struct iref *shown(struct iref *r)
{
    for (int depth = 0; r && r->override && depth < 32; ++depth) r = r->override;
    return r;
}

static struct iref *data_ref(const uint8_t *family, uint32_t size)
{
    uint32_t total = icon_family_valid(family, size);
    if (!total) return NULL;
    struct iref *r = new_ref(REF_DATA);
    if (!r) return NULL;
    r->family = malloc(total);
    if (r->family) memcpy(r->family, family, total);
    r->size = r->family ? total : 0;
    return r;
}

static struct iref *host_ref(IconRef h)
{
    if (!h) return NULL;
    CFIndex n = live ? CFDictionaryGetCount(live) : 0;
    const void **values = n ? malloc(sizeof(void *) * (size_t)n) : NULL;
    struct iref *found = NULL;
    if (values) {
        CFDictionaryGetKeysAndValues(live, NULL, values);
        for (CFIndex k = 0; k < n && !found; ++k) {
            struct iref *r = (struct iref *)values[k];
            if (r->kind == REF_HOST && r->host == h) found = r;
        }
        free(values);
    }
    if (found) {
        ReleaseIconRef(h);
        acquire(found);
        return found;
    }
    struct iref *r = new_ref(REF_HOST);
    if (r) r->host = h;
    else ReleaseIconRef(h);
    return r;
}

static const struct {
    uint8_t dt;
    uint32_t type;
} desktop_types[] = {{1, 'ICN#'}, {2, 'icl4'}, {3, 'icl8'}, {4, 'ics#'}, {5, 'ics4'}, {6, 'ics8'}};

static uint8_t *desktop_family(uint32_t creator, uint32_t type, uint32_t *size)
{
    uint8_t *p = malloc(8);
    uint32_t total = 8;
    int any = 0;
    if (!p) return NULL;
    qt_put32(p, 'icns');
    qt_put32(p + 4, 8);
    for (int k = 0; k < 6; ++k) {
        uint8_t data[1024];
        uint32_t n = s32_desktop_icon(creator, type, desktop_types[k].dt, data, sizeof(data));
        if (!n) continue;
        uint32_t next_size;
        uint8_t *next = icon_family_put(p, total, desktop_types[k].type, data, n, &next_size);
        if (!next) continue;
        free(p);
        p = next;
        total = next_size;
        any = 1;
    }
    if (!any) {
        free(p);
        return NULL;
    }
    *size = total;
    return p;
}

static struct iref *known_ref(uint32_t creator, uint32_t type)
{
    struct iref *r = find_key(registry, nregistry, creator, type);
    if (r) {
        acquire(r);
        return r;
    }
    r = find_key(desktop, ndesktop, creator, type);
    if (r) {
        acquire(r);
        return r;
    }
    uint32_t size;
    uint8_t *family = desktop_family(creator, type, &size);
    if (!family) return NULL;
    r = new_ref(REF_DESKTOP);
    if (!r) {
        free(family);
        return NULL;
    }
    r->family = family;
    r->size = size;
    r->creator = creator;
    r->type = type;
    add_key(&desktop, &ndesktop, creator, type, r);
    return r;
}

static int32_t get_icon_ref(uint32_t creator, uint32_t type, struct iref **out)
{
    *out = known_ref(creator, type);
    if (*out) return noErr;
    IconRef h = NULL;
    OSErr err = GetIconRef(kOnSystemDisk, creator, type, &h);
    if (err) return err;
    *out = host_ref(h);
    return *out ? noErr : memFullErr;
}

static void put_ref(uint32_t out, struct iref *r)
{
    if (out) gw32(out, r ? r->handle : 0);
}

static int render_ref(struct iref *r, int w, int h, int depth, int masks, struct icon_px *out, int nesting);

static int host_render(IconRef host, int w, int h, int align, int transform, const RGBColor *label, uint32_t flags,
                       struct icon_px *out)
{
    if (!icon_alloc(out, w, h, 1)) return 0;
    uint8_t *px = calloc((size_t)w * (size_t)h, 4);
    CGColorSpaceRef space = CGColorSpaceCreateDeviceRGB();
    CGContextRef cg = px ? CGBitmapContextCreate(px, (size_t)w, (size_t)h, 8, (size_t)w * 4, space,
                                                 kCGImageAlphaPremultipliedLast | kCGBitmapByteOrder32Big)
                         : NULL;
    CGColorSpaceRelease(space);
    int ok = 0;
    if (cg) {
        CGRect r = CGRectMake(0, 0, w, h);
        ok = PlotIconRefInContext(cg, &r, (IconAlignmentType)align, (IconTransformType)transform, label,
                                  (PlotIconRefFlags)flags, host) == noErr;
        CGContextRelease(cg);
    }
    for (int k = 0; ok && k < w * h; ++k) {
        unsigned a = px[4 * k + 3];
        out->alpha[k] = (uint8_t)a;
        for (int j = 0; j < 3; ++j) {
            unsigned c = a ? (px[4 * k + j] * 255u + a / 2) / a : 0;
            out->rgb[3 * k + j] = (uint16_t)((c > 255 ? 255 : c) * 257);
        }
    }
    free(px);
    if (!ok) icon_free(out);
    return ok;
}

static void composite_over(struct icon_px *bottom, const struct icon_px *top)
{
    for (int k = 0; k < bottom->w * bottom->h; ++k) {
        unsigned at = top->alpha[k], ab = bottom->alpha[k];
        unsigned a = at + ab * (255 - at) / 255;
        for (int j = 0; j < 3 && bottom->rgb && top->rgb; ++j) {
            unsigned ct = top->rgb[3 * k + j], cb = bottom->rgb[3 * k + j];
            bottom->rgb[3 * k + j] = a ? (uint16_t)((ct * at + cb * ab * (255 - at) / 255) / a) : 0;
        }
        bottom->alpha[k] = (uint8_t)a;
    }
    bottom->mono = bottom->mono && top->mono;
    bottom->bits = bottom->bits && top->bits;
}

static int render_ref(struct iref *r, int w, int h, int depth, int masks, struct icon_px *out, int nesting)
{
    r = shown(r);
    if (!r || nesting > 16 || w <= 0 || h <= 0) return 0;
    if (r->kind == REF_COMPOSITE) {
        struct icon_px top;
        int a = render_ref(r->parts[0], w, h, depth, masks, out, nesting + 1);
        int b = render_ref(r->parts[1], w, h, depth, masks, &top, nesting + 1);
        if (a && b) {
            composite_over(out, &top);
            icon_free(&top);
        } else if (b) {
            *out = top;
        }
        return a || b;
    }
    if (r->kind == REF_HOST) {
        if (!host_render(r->host, w, h, kAlignNone, kTransformNone, NULL, masks ? kPlotIconRefNoImage : 0, out)) return 0;
        if (masks) {
            for (int k = 0; k < w * h; ++k) out->alpha[k] = out->alpha[k] >= 128 ? 255 : 0;
            out->bits = 1;
        }
        return 1;
    }
    struct icon_src s;
    struct icon_blob holder;
    icon_family_src(&s, r->family, r->size, &holder);
    return masks ? icon_render_mask(&s, w, h, out) : icon_render(&s, w, h, depth, out);
}

static int host_only(struct iref *r)
{
    r = shown(r);
    return r && r->kind == REF_HOST;
}

#define REF_ARG(var, index, fail)                                                                                      \
    pthread_mutex_lock(&lock);                                                                                         \
    struct iref *var = ref_of(A(c, index));                                                                            \
    if (!var) {                                                                                                        \
        pthread_mutex_unlock(&lock);                                                                                   \
        R32(c, (uint32_t)(fail));                                                                                      \
        return;                                                                                                        \
    }

#define DONE(value)                                                                                                    \
    do {                                                                                                               \
        pthread_mutex_unlock(&lock);                                                                                   \
        R32(c, (uint32_t)(value));                                                                                     \
        return;                                                                                                        \
    } while (0)

BRIDGE(b_AcquireIconRef)
{
    REF_ARG(r, 0, invalidIconRefErr);
    acquire(r);
    DONE(noErr);
}

BRIDGE(b_ReleaseIconRef)
{
    REF_ARG(r, 0, invalidIconRefErr);
    release(r);
    DONE(noErr);
}

BRIDGE(b_GetIconRefOwners)
{
    REF_ARG(r, 0, invalidIconRefErr);
    if (!A(c, 1)) DONE(paramErr);
    gw16(A(c, 1), (uint16_t)(r->count > 0xffff ? 0xffff : r->count));
    DONE(noErr);
}

BRIDGE(b_IsValidIconRef)
{
    pthread_mutex_lock(&lock);
    int ok = ref_of(A(c, 0)) != NULL;
    pthread_mutex_unlock(&lock);
    R32(c, (uint32_t)ok);
}

BRIDGE(b_GetIconRef)
{
    if (!A(c, 3)) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    pthread_mutex_lock(&lock);
    struct iref *r;
    int32_t err = get_icon_ref(A(c, 1), A(c, 2), &r);
    if (!err) put_ref(A(c, 3), r);
    DONE(err);
}

BRIDGE(b_GetIconRefFromTypeInfo)
{
    uint32_t creator = A(c, 0), type = A(c, 1), out = A(c, 5);
    if (!out) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    CFTypeRef ext = A(c, 2) ? s32_cf_from_guest(A(c, 2)) : NULL, mime = A(c, 3) ? s32_cf_from_guest(A(c, 3)) : NULL;
    pthread_mutex_lock(&lock);
    struct iref *r = NULL;
    int32_t err;
    if (!ext && !mime && creator && type) {
        err = get_icon_ref(creator, type, &r);
    } else if (!ext && !mime && !creator && !type) {
        err = get_icon_ref(kSystemIconsCreator, kGenericDocumentIcon, &r);
    } else {
        IconRef h = NULL;
        err = GetIconRefFromTypeInfo(creator, type, (CFStringRef)ext, (CFStringRef)mime, kIconServicesNormalUsageFlag, &h);
        if (!err) r = host_ref(h);
        if (!err && !r) err = memFullErr;
    }
    if (!err) put_ref(out, r);
    DONE(err);
}

static int custom_enabled(void) { return !custom_disabled; }

static int32_t file_icon(const char *path, uint32_t out, uint32_t label)
{
    struct stat st;
    if (!path || stat(path, &st) != 0) return fnfErr;
    uint8_t info[32];
    s32_finder_info_read(path, info);
    uint16_t flags = qt_be16(info + 8);
    uint32_t type = qt_be32(info), creator = qt_be32(info + 4);
    struct iref *r = NULL;
    if (!S_ISDIR(st.st_mode) && (!(flags & kHasCustomIcon) || !custom_enabled()) && (creator || type))
        r = known_ref(creator, type);
    if (!r) {
        FSRef ref;
        IconRef h = NULL;
        OSStatus err = FSPathMakeRef((const UInt8 *)path, &ref, NULL);
        if (!err) err = GetIconRefFromFileInfo(&ref, 0, NULL, kFSCatInfoNone, NULL, kIconServicesNormalUsageFlag, &h, NULL);
        if (err) return err;
        r = host_ref(h);
        if (!r) return memFullErr;
    }
    put_ref(out, r);
    if (label) gw16(label, (uint16_t)((flags & kColor) >> 1));
    return noErr;
}

BRIDGE(b_GetIconRefFromFile)
{
    char path[PATH_MAX];
    if (!A(c, 0) || !A(c, 1)) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    int16_t err = s32_spec_path(A(c, 0), path, sizeof(path));
    if (err) {
        R32(c, (uint32_t)(int32_t)err);
        return;
    }
    pthread_mutex_lock(&lock);
    DONE(file_icon(path, A(c, 1), A(c, 2)));
}

BRIDGE(b_GetIconRefFromFileInfo)
{
    if (!A(c, 0) || !A(c, 6)) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    const char *path = s32_fsref_path(A(c, 0));
    pthread_mutex_lock(&lock);
    DONE(file_icon(path, A(c, 6), A(c, 7)));
}

BRIDGE(b_GetIconRefFromFolder)
{
    int16_t vref = (int16_t)A(c, 0);
    int32_t folder = (int32_t)A(c, 2);
    if (!A(c, 5)) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    char path[PATH_MAX];
    int16_t err = s32_resolve(vref, folder, NULL, path, sizeof(path));
    struct stat st;
    if (!err && (stat(path, &st) != 0 || !S_ISDIR(st.st_mode))) err = dirNFErr;
    if (err) {
        R32(c, (uint32_t)(int32_t)(err == fnfErr ? dirNFErr : err));
        return;
    }
    FSRef ref;
    FSCatalogInfo info;
    IconRef h = NULL;
    OSStatus status = FSPathMakeRef((const UInt8 *)path, &ref, NULL);
    if (!status) status = FSGetCatalogInfo(&ref, kFSCatInfoVolume | kFSCatInfoNodeID | kFSCatInfoParentDirID, &info, NULL, NULL, NULL);
    if (!status && GetIconRefFromFolder(info.volume, (SInt32)info.parentDirID, (SInt32)info.nodeID, (SInt8)A(c, 3),
                                        (SInt8)A(c, 4), &h) != noErr)
        status = GetIconRefFromFileInfo(&ref, 0, NULL, kFSCatInfoNone, NULL, kIconServicesNormalUsageFlag, &h, NULL);
    if (status) {
        R32(c, (uint32_t)status);
        return;
    }
    pthread_mutex_lock(&lock);
    struct iref *r = host_ref(h);
    put_ref(A(c, 5), r);
    DONE(r ? noErr : memFullErr);
}

BRIDGE(b_GetIconRefFromIconFamilyPtr)
{
    uint32_t ptr = A(c, 0), size = A(c, 1);
    if (!ptr || !A(c, 2)) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    const uint8_t *p = g2h(ptr);
    if ((int32_t)size < 8 || !icon_family_valid(p, size)) {
        R32(c, (uint32_t)noIconDataAvailableErr);
        return;
    }
    pthread_mutex_lock(&lock);
    struct iref *r = data_ref(p, size);
    put_ref(A(c, 2), r);
    DONE(r ? noErr : memFullErr);
}

_Thread_local int icon_ref_upright;

static int32_t family_from_file(int16_t refnum, int16_t id, uint8_t **bytes, uint32_t *size)
{
    const char *get = refnum >= 0 ? "_Get1Resource" : "_GetResource";
    uint32_t saved = guest("_CurResFile", NULL, 0) & 0xffff, use = (uint32_t)(int32_t)refnum;
    if (refnum >= 0) guest("_UseResFile", &use, 1);
    uint32_t args[2] = {'icns', (uint32_t)(int32_t)id};
    uint32_t h = guest(get, args, 2);
    if (h && !gr32(h)) guest("_LoadResource", &h, 1);
    int32_t err = afpItemNotFound;
    *bytes = NULL;
    if (h && gr32(h) && icon_family_valid(g2h(gr32(h)), s32_handle_size(h))) {
        uint32_t total = icon_family_valid(g2h(gr32(h)), s32_handle_size(h));
        if ((*bytes = malloc(total))) {
            memcpy(*bytes, g2h(gr32(h)), total);
            *size = total;
            err = noErr;
        }
    } else {
        static const uint32_t classic[] = {'ICN#', 'icl4', 'icl8', 'ics#', 'ics4', 'ics8', 'icm#', 'icm4', 'icm8'};
        uint8_t *p = malloc(8);
        uint32_t total = 8;
        if (p) {
            qt_put32(p, 'icns');
            qt_put32(p + 4, 8);
        }
        for (int k = 0; p && k < 9; ++k) {
            args[0] = classic[k];
            uint32_t r = guest(get, args, 2);
            if (r && !gr32(r)) guest("_LoadResource", &r, 1);
            if (!r || !gr32(r)) continue;
            uint32_t next_size;
            uint8_t *next = icon_family_put(p, total, classic[k], g2h(gr32(r)), s32_handle_size(r), &next_size);
            if (!next) continue;
            free(p);
            p = next;
            total = next_size;
            err = noErr;
        }
        if (err) free(p);
        else {
            *bytes = p;
            *size = total;
        }
    }
    use = (uint32_t)(int32_t)(int16_t)saved;
    if (refnum >= 0) guest("_UseResFile", &use, 1);
    return err;
}

static int32_t family_from_resource(uint32_t spec, int16_t id, uint8_t **bytes, uint32_t *size)
{
    char path[PATH_MAX];
    int16_t err = s32_spec_path(spec, path, sizeof(path));
    struct stat st;
    if (err || stat(path, &st) != 0) return err && err != fnfErr ? err : fnfErr;
    uint32_t cells = gcalloc(1, 4);
    if (!cells) return memFullErr;
    uint32_t args[3] = {spec, cells, cells + 2};
    int open = (guest("_FSpResourceFileAlreadyOpen", args, 3) & 0xff) != 0;
    int16_t refnum = (int16_t)gr16(cells + 2);
    gfree(cells);
    int opened = 0;
    if (!open) {
        uint32_t saved = guest("_CurResFile", NULL, 0) & 0xffff;
        uint32_t oargs[2] = {spec, fsRdPerm};
        refnum = (int16_t)guest("_FSpOpenResFile", oargs, 2);
        uint32_t back = (uint32_t)(int32_t)(int16_t)saved;
        guest("_UseResFile", &back, 1);
        if (refnum < 0) return noSuchIconErr;
        opened = 1;
    }
    int32_t result = family_from_file(refnum, id, bytes, size);
    if (opened) {
        uint32_t close = (uint32_t)(int32_t)refnum;
        guest("_CloseResFile", &close, 1);
    }
    return result;
}

static void unregister(struct iref *r)
{
    drop_key(&registry, &nregistry, r);
    unhold(r);
}

static struct iref *register_family(uint32_t creator, uint32_t type, const uint8_t *family, uint32_t size)
{
    struct iref *r = data_ref(family, size);
    if (!r) return NULL;
    struct iref *old = find_key(registry, nregistry, creator, type);
    if (old && !old->count) unregister(old);
    r->creator = creator;
    r->type = type;
    add_key(&registry, &nregistry, creator, type, r);
    r->holds = 1;
    return r;
}

static int32_t register_bytes(uint32_t creator, uint32_t type, uint8_t *family, uint32_t size, uint32_t out)
{
    struct iref *r = register_family(creator, type, family, size);
    free(family);
    put_ref(out, r);
    return r ? noErr : memFullErr;
}

static int registered(uint32_t creator, uint32_t type, uint32_t out)
{
    struct iref *r = find_key(registry, nregistry, creator, type);
    if (!r || !r->count) return 0;
    acquire(r);
    put_ref(out, r);
    return 1;
}

BRIDGE(b_RegisterIconRefFromIconFamily)
{
    uint32_t creator = A(c, 0), type = A(c, 1), family = A(c, 2), out = A(c, 3);
    if (!out) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    pthread_mutex_lock(&lock);
    if (!family || !gr32(family)) DONE(paramErr);
    if (!icon_family_valid(g2h(gr32(family)), s32_handle_size(family))) DONE(noIconDataAvailableErr);
    struct iref *r = register_family(creator, type, g2h(gr32(family)), s32_handle_size(family));
    put_ref(out, r);
    DONE(r ? noErr : memFullErr);
}

BRIDGE(b_RegisterIconRefFromResource)
{
    uint32_t creator = A(c, 0), type = A(c, 1), spec = A(c, 2), out = A(c, 4);
    int16_t id = (int16_t)A(c, 3);
    if (!out || !spec || !id) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    pthread_mutex_lock(&lock);
    if (registered(creator, type, out)) DONE(noErr);
    uint8_t *family;
    uint32_t size;
    int32_t err = family_from_resource(spec, id, &family, &size);
    if (err) DONE(err);
    DONE(register_bytes(creator, type, family, size, out));
}

static int32_t read_family_path(const char *path, uint8_t **bytes, uint32_t *size)
{
    if (!path) return fnfErr;
    FILE *f = fopen(path, "rb");
    if (!f) return fnfErr;
    struct stat st;
    uint8_t header[8];
    int32_t err = noIconDataAvailableErr;
    *bytes = NULL;
    if (fstat(fileno(f), &st) == 0 && fread(header, 1, 8, f) == 8 && qt_be32(header) == 'icns') {
        uint32_t total = qt_be32(header + 4);
        if (total >= 8 && (off_t)total <= st.st_size && (*bytes = malloc(total))) {
            memcpy(*bytes, header, 8);
            if (total == 8 || fread(*bytes + 8, 1, total - 8, f) == total - 8) {
                *size = total;
                err = noErr;
            } else {
                free(*bytes);
                *bytes = NULL;
                err = ioErr;
            }
        }
    }
    fclose(f);
    return err;
}

static int32_t register_file(uint32_t creator, uint32_t type, const char *path, uint32_t out)
{
    if (!out) return paramErr;
    int fresh = creator == kSystemIconsCreator && type == 0;
    if (!fresh && registered(creator, type, out)) return noErr;
    uint8_t *family;
    uint32_t size;
    int32_t err = read_family_path(path, &family, &size);
    if (err) return err;
    if (!fresh) return register_bytes(creator, type, family, size, out);
    struct iref *r = data_ref(family, size);
    free(family);
    put_ref(out, r);
    return r ? noErr : memFullErr;
}

BRIDGE(b_RegisterIconRefFromIconFile)
{
    char path[PATH_MAX];
    int16_t err = A(c, 2) ? s32_spec_path(A(c, 2), path, sizeof(path)) : paramErr;
    if (err) {
        R32(c, (uint32_t)(int32_t)err);
        return;
    }
    pthread_mutex_lock(&lock);
    DONE(register_file(A(c, 0), A(c, 1), path, A(c, 3)));
}

BRIDGE(b_RegisterIconRefFromFSRef)
{
    if (!A(c, 2)) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    const char *path = s32_fsref_path(A(c, 2));
    pthread_mutex_lock(&lock);
    DONE(register_file(A(c, 0), A(c, 1), path, A(c, 3)));
}

BRIDGE(b_UnregisterIconRef)
{
    pthread_mutex_lock(&lock);
    for (int k = nregistry - 1; k >= 0; --k) {
        struct iref *r = registry[k].ref;
        if (registry[k].creator != A(c, 0) || registry[k].type != A(c, 1) || !r->holds) continue;
        if (r->count) r->holds = 0;
        else unregister(r);
    }
    DONE(noErr);
}

BRIDGE(b_UpdateIconRef)
{
    REF_ARG(r, 0, invalidIconRefErr);
    if (r->kind == REF_DESKTOP) {
        uint32_t size;
        uint8_t *family = desktop_family(r->creator, r->type, &size);
        if (family) {
            free(r->family);
            r->family = family;
            r->size = size;
        }
    }
    if (r->kind == REF_DATA) DONE(noSuchIconErr);
    free(r->derived);
    r->derived = NULL;
    r->derived_size = 0;
    DONE(noErr);
}

static void set_override(struct iref *r, struct iref *with)
{
    struct iref *old = r->override;
    r->override = with;
    if (old) release(old);
}

BRIDGE(b_OverrideIconRef)
{
    REF_ARG(r, 0, invalidIconRefErr);
    struct iref *with = ref_of(A(c, 1));
    if (!with) DONE(invalidIconRefErr);
    if (with == r) DONE(paramErr);
    acquire(with);
    set_override(r, with);
    DONE(noErr);
}

BRIDGE(b_OverrideIconRefFromResource)
{
    REF_ARG(r, 0, invalidIconRefErr);
    int16_t id = (int16_t)A(c, 2);
    if (!A(c, 1) || !id) DONE(paramErr);
    uint8_t *family;
    uint32_t size;
    int32_t err = family_from_resource(A(c, 1), id, &family, &size);
    if (err) DONE(err);
    struct iref *with = data_ref(family, size);
    free(family);
    if (!with) DONE(memFullErr);
    set_override(r, with);
    DONE(noErr);
}

BRIDGE(b_RemoveIconRefOverride)
{
    REF_ARG(r, 0, invalidIconRefErr);
    set_override(r, NULL);
    DONE(noErr);
}

BRIDGE(b_CompositeIconRef)
{
    REF_ARG(bg, 0, invalidIconRefErr);
    struct iref *fg = ref_of(A(c, 1));
    if (!fg) DONE(invalidIconRefErr);
    if (!A(c, 2)) DONE(paramErr);
    struct iref *r = new_ref(REF_COMPOSITE);
    if (!r) DONE(memFullErr);
    acquire(bg);
    acquire(fg);
    r->parts[0] = bg;
    r->parts[1] = fg;
    put_ref(A(c, 2), r);
    DONE(noErr);
}

BRIDGE(b_IsIconRefComposite)
{
    REF_ARG(r, 0, invalidIconRefErr);
    int composite = r->kind == REF_COMPOSITE;
    if (A(c, 1)) put_ref(A(c, 1), composite ? r->parts[0] : NULL);
    if (A(c, 2)) put_ref(A(c, 2), composite ? r->parts[1] : NULL);
    DONE(noErr);
}

static int16_t variant_transform(uint32_t variant)
{
    switch (variant) {
    case kOpenIconVariant: return kTransformOpen;
    case kOpenDropIconVariant: return kTransformSelectedOpen;
    case kDropIconVariant: return kTransformSelected;
    }
    return kTransformNone;
}

static struct iref *variant_of(struct iref *r, uint32_t type)
{
    for (int k = 0; k < r->nvariants; ++k)
        if (r->variants[k].type == type) return r->variants[k].ref;
    return NULL;
}

static void keep_variant(struct iref *r, uint32_t type, struct iref *v)
{
    struct variant *bigger = realloc(r->variants, sizeof(*bigger) * (size_t)(r->nvariants + 1));
    if (!bigger) return;
    r->variants = bigger;
    r->variants[r->nvariants++] = (struct variant){type, v};
    v->holds = 1;
}

static struct iref *variant_data(const uint8_t *p, uint32_t length)
{
    if (icon_family_valid(p, length)) return data_ref(p, length);
    uint8_t *family = malloc(8 + length);
    if (!family) return NULL;
    qt_put32(family, 'icns');
    qt_put32(family + 4, 8 + length);
    memcpy(family + 8, p, length);
    struct iref *v = data_ref(family, 8 + length);
    free(family);
    return v;
}

BRIDGE(b_GetIconRefVariant)
{
    REF_ARG(r, 0, 0);
    uint32_t type = A(c, 1), out = A(c, 2);
    int16_t transform = variant_transform(type);
    struct iref *v = variant_of(r, type);
    if (v) {
        transform = kTransformNone;
    } else if (r->kind == REF_DATA || r->kind == REF_DESKTOP) {
        uint32_t offset, length;
        if (icon_family_find(r->family, r->size, type, &offset, &length)) {
            v = variant_data(r->family + offset, length);
            if (v) {
                keep_variant(r, type, v);
                transform = kTransformNone;
            }
        }
    } else if (r->kind == REF_HOST) {
        IconTransformType t = kTransformNone;
        IconRef h = GetIconRefVariant(r->host, type, &t);
        transform = t;
        if (h && h != r->host) {
            v = host_ref(h);
            if (v) keep_variant(r, type, v);
        } else if (h) {
            ReleaseIconRef(h);
        }
    }
    if (out) gw16(out, (uint16_t)transform);
    if (v && !v->count) v->count = 1;
    acquire(r);
    DONE(v ? v->handle : r->handle);
}

static int data_has(struct iref *r, uint32_t kind, int nesting)
{
    r = shown(r);
    if (!r || nesting > 16) return 0;
    if (r->kind == REF_COMPOSITE) return data_has(r->parts[0], kind, nesting + 1) || data_has(r->parts[1], kind, nesting + 1);
    if (r->kind == REF_HOST) return IsDataAvailableInIconRef(kind, r->host) != 0;
    static const uint32_t argb[4][3] = {{'ic04', 'is32', 's8mk'}, {'ic05', 'il32', 'l8mk'}, {'ic06', 'ih32', 'h8mk'}, {'ic07', 'it32', 't8mk'}};
    uint32_t offset, length;
    for (int k = 0; k < 4; ++k)
        if (argb[k][0] == kind)
            return icon_family_find(r->family, r->size, argb[k][1], &offset, &length) &&
                   icon_family_find(r->family, r->size, argb[k][2], &offset, &length);
    return icon_family_find(r->family, r->size, kind, &offset, &length);
}

BRIDGE(b_IsDataAvailableInIconRef)
{
    REF_ARG(r, 1, 0);
    DONE(data_has(r, A(c, 0), 0));
}

static uint32_t present_selector(struct iref *r, int nesting)
{
    r = shown(r);
    if (!r || nesting > 16) return 0;
    if (r->kind == REF_COMPOSITE) return present_selector(r->parts[0], nesting + 1) | present_selector(r->parts[1], nesting + 1);
    uint32_t bits = 0;
    for (int k = 0; k < ICON_SLOTS; ++k) {
        uint32_t offset, length;
        if (r->kind == REF_HOST ? icon_types[k].cls != ICLS_MINI
                                : icon_family_find(r->family, r->size, icon_types[k].type, &offset, &length))
            bits |= icon_types[k].selector;
    }
    return bits;
}

BRIDGE(b_GetIconSizesFromIconRef)
{
    REF_ARG(r, 3, invalidIconRefErr);
    if (!A(c, 1)) DONE(paramErr);
    gw32(A(c, 1), A(c, 0) & present_selector(r, 0));
    DONE(noErr);
}

static uint8_t *derive_family(struct iref *r, uint32_t *size)
{
    static const int classes[3] = {ICLS_SMALL, ICLS_LARGE, ICLS_HUGE};
    uint8_t *p = malloc(8);
    uint32_t total = 8;
    if (!p) return NULL;
    qt_put32(p, 'icns');
    qt_put32(p + 4, 8);
    uint32_t t4 = qd_standard_table(4), t8 = qd_standard_table(8);
    for (int c = 0; c < 3; ++c) {
        int side = icon_class_w(classes[c]), n = side * side;
        struct icon_px px;
        if (!render_ref(r, side, side, 32, 0, &px, 0)) continue;
        int rb = side / 8;
        uint8_t *bw = calloc(1, (size_t)(2 * rb * side)), *i4 = calloc(1, (size_t)(n / 2)), *i8 = calloc(1, (size_t)n);
        uint8_t *rgb = malloc((size_t)(4 * n)), *deep = malloc((size_t)n);
        if (bw && i4 && i8 && rgb && deep) {
            for (int k = 0; k < n; ++k) {
                int x = k % side, y = k / side, in = px.alpha[k] >= 128;
                const uint16_t *s = px.rgb + 3 * k;
                rgb[4 * k] = 0xff;
                for (int j = 0; j < 3; ++j) rgb[4 * k + 1 + j] = (uint8_t)(s[j] >> 8);
                deep[k] = px.alpha[k];
                if (!in) continue;
                bw[rb * side + y * rb + x / 8] |= (uint8_t)(0x80 >> (x & 7));
                if (0.30 * s[0] + 0.59 * s[1] + 0.11 * s[2] < 32767.5) bw[y * rb + x / 8] |= (uint8_t)(0x80 >> (x & 7));
                uint32_t index4 = qd_ctab_index(t4, s) & 15;
                i4[k / 2] |= (uint8_t)(index4 << (k & 1 ? 0 : 4));
                i8[k] = (uint8_t)qd_ctab_index(t8, s);
            }
            struct icon_blob packed;
            int have_packed = icon_pack32(icon_types[icon_slot(classes[c], IK_32)].type, rgb, (uint32_t)(4 * n), &packed);
            const struct {
                int kind;
                const uint8_t *data;
                uint32_t size;
            } parts[5] = {{IK_1, bw, (uint32_t)(2 * rb * side)},
                          {IK_4, i4, (uint32_t)(n / 2)},
                          {IK_8, i8, (uint32_t)n},
                          {IK_32, have_packed ? packed.bytes : rgb, have_packed ? packed.size : (uint32_t)(4 * n)},
                          {IK_MASK, deep, (uint32_t)n}};
            for (int k = 0; k < 5; ++k) {
                uint32_t next_size;
                uint8_t *next = icon_family_put(p, total, icon_types[icon_slot(classes[c], parts[k].kind)].type, parts[k].data,
                                                parts[k].size, &next_size);
                if (!next) continue;
                free(p);
                p = next;
                total = next_size;
            }
            if (have_packed) icon_blob_free(&packed);
        }
        free(bw);
        free(i4);
        free(i8);
        free(rgb);
        free(deep);
        icon_free(&px);
    }
    if (t4) s32_handle_dispose(t4);
    if (t8) s32_handle_dispose(t8);
    *size = total;
    return p;
}

static const uint8_t *family_bytes(struct iref *r, uint32_t *size)
{
    struct iref *s = shown(r);
    if (s && (s->kind == REF_DATA || s->kind == REF_DESKTOP)) {
        *size = s->size;
        return s->family;
    }
    if (!s) return NULL;
    if (!s->derived) s->derived = derive_family(s, &s->derived_size);
    *size = s->derived_size;
    return s->derived;
}

BRIDGE(b_IconRefToIconFamily)
{
    REF_ARG(r, 0, invalidIconRefErr);
    uint32_t which = A(c, 1), out = A(c, 2);
    if (!out) DONE(paramErr);
    uint32_t size = 0;
    const uint8_t *family = family_bytes(r, &size);
    uint8_t *p = malloc(8);
    uint32_t total = 8;
    int any = 0;
    if (!p) DONE(memFullErr);
    qt_put32(p, 'icns');
    qt_put32(p + 4, 8);
    for (int k = 0; family && k < ICON_TYPES; ++k) {
        int wanted = k < ICON_SLOTS ? (icon_types[k].selector & which) != 0 : which == kSelectorAllAvailableData;
        uint32_t offset, length, next_size;
        if (!wanted || !icon_family_find(family, size, icon_types[k].type, &offset, &length)) continue;
        uint8_t *next = icon_family_put(p, total, icon_types[k].type, family + offset, length, &next_size);
        if (!next) continue;
        free(p);
        p = next;
        total = next_size;
        any = 1;
    }
    gw32(out, any ? icon_handle_from(p, total) : 0);
    free(p);
    DONE(any ? noErr : memFullErr);
}

static int mask_empty(struct iref *r, int nesting)
{
    r = shown(r);
    if (!r || nesting > 16) return 1;
    if (r->kind == REF_COMPOSITE) return mask_empty(r->parts[0], nesting + 1) && mask_empty(r->parts[1], nesting + 1);
    if (r->kind == REF_HOST) {
        struct icon_px px;
        if (!render_ref(r, 32, 32, 32, 1, &px, nesting)) return 1;
        int empty = !icon_hit_rect(&px, 0, 0, 32, 32);
        icon_free(&px);
        return empty;
    }
    for (int k = 0; k < ICON_TYPES; ++k) {
        int kind = icon_types[k].kind;
        if (kind != IK_1 && kind != IK_MASK && kind != IK_ARGB) continue;
        struct icon_blob b;
        if (!icon_family_member(r->family, r->size, k, &b)) continue;
        uint32_t start = kind == IK_1 ? icon_types[k].bytes / 2 : 0, step = kind == IK_ARGB ? 4 : 1;
        int any = 0;
        for (uint32_t i = start; i < b.size && !any; i += step) any = b.bytes[i] != 0;
        icon_blob_free(&b);
        if (any) return 0;
    }
    return 1;
}

BRIDGE(b_IsIconRefMaskEmpty)
{
    REF_ARG(r, 0, 0);
    DONE(mask_empty(r, 0));
}

static int render_for(struct iref *r, int w, int h, int align, int transform, const uint16_t *label, int depth,
                      const RGBColor *host_label, uint32_t host_flags, struct icon_px *out)
{
    if (host_only(r)) return host_render(shown(r)->host, w, h, align, transform, host_label, host_flags, out);
    if (!render_ref(r, w, h, depth, 0, out, 0)) return 0;
    icon_align(out, align);
    return 1;
}

BRIDGE(b_PlotIconRef)
{
    REF_ARG(r, 4, invalidIconRefErr);
    if (!A(c, 0)) DONE(paramErr);
    int16_t rect[4];
    qd_read_rect(A(c, 0), rect);
    int w = rect[3] - rect[1], h = rect[2] - rect[0];
    if (w <= 0 || h <= 0) DONE(noErr);
    int16_t align = (int16_t)A(c, 1), transform = (int16_t)A(c, 2);
    struct icon_px px;
    if (!render_for(r, w, h, align, transform, NULL, icon_port_depth(), NULL, 0, &px)) DONE(noMaskFoundErr);
    if (!host_only(r)) icon_ref_transform(&px, transform, NULL, 1);
    icon_draw_port(&px, rect);
    icon_free(&px);
    DONE(noErr);
}

static void read_cgrect(uint32_t a, CGRect *r)
{
    float f[4];
    memcpy(f, g2h(a), 16);
    *r = CGRectMake(f[0], f[1], f[2], f[3]);
}

BRIDGE(b_PlotIconRefInContext)
{
    REF_ARG(r, 6, invalidIconRefErr);
    CGContextRef cg = A(c, 0) ? (CGContextRef)s32_cf_from_guest(A(c, 0)) : NULL;
    if (!cg || !A(c, 1)) DONE(paramErr);
    CGRect rect;
    read_cgrect(A(c, 1), &rect);
    int16_t align = (int16_t)A(c, 2), transform = (int16_t)A(c, 3);
    uint32_t flags = A(c, 5);
    RGBColor label;
    uint16_t label16[3];
    if (A(c, 4)) {
        for (int j = 0; j < 3; ++j) label16[j] = gr16(A(c, 4) + 2 * (uint32_t)j);
        label.red = label16[0], label.green = label16[1], label.blue = label16[2];
    }
    if (host_only(r)) {
        CGContextSaveGState(cg);
        if (icon_ref_upright && icon_cg_flipped(cg)) {
            CGContextTranslateCTM(cg, rect.origin.x, rect.origin.y + rect.size.height);
            CGContextScaleCTM(cg, 1, -1);
            rect.origin = CGPointZero;
        }
        OSStatus err = PlotIconRefInContext(cg, &rect, (IconAlignmentType)align, (IconTransformType)transform,
                                            A(c, 4) ? &label : NULL, (PlotIconRefFlags)flags, shown(r)->host);
        CGContextRestoreGState(cg);
        DONE(err);
    }
    int w = (int)lround(rect.size.width), h = (int)lround(rect.size.height);
    if (w <= 0 || h <= 0) DONE(noErr);
    struct icon_px px;
    if (!render_for(r, w, h, align, transform, NULL, 32, NULL, 0, &px)) DONE(noMaskFoundErr);
    icon_ref_transform(&px, transform, A(c, 4) ? label16 : NULL, 0);
    icon_draw_cg(cg, rect, &px, flags, icon_ref_upright);
    icon_free(&px);
    DONE(noErr);
}

static int ref_mask(struct iref *r, int w, int h, int align, struct icon_px *out)
{
    if (w <= 0 || h <= 0 || !render_ref(r, w, h, 32, 1, out, 0)) return 0;
    icon_align(out, align);
    return 1;
}

BRIDGE(b_PtInIconRef)
{
    REF_ARG(r, 4, 0);
    if (!A(c, 0) || !A(c, 1)) DONE(0);
    int16_t rect[4], v = (int16_t)gr16(A(c, 0)), h = (int16_t)gr16(A(c, 0) + 2);
    qd_read_rect(A(c, 1), rect);
    struct icon_px px;
    if (!ref_mask(r, rect[3] - rect[1], rect[2] - rect[0], (int16_t)A(c, 2), &px)) DONE(0);
    int hit = icon_hit_point(&px, h - rect[1], v - rect[0]);
    icon_free(&px);
    DONE(hit);
}

BRIDGE(b_RectInIconRef)
{
    REF_ARG(r, 4, 0);
    if (!A(c, 0) || !A(c, 1)) DONE(0);
    int16_t t[4], rect[4];
    qd_read_rect(A(c, 0), t);
    qd_read_rect(A(c, 1), rect);
    struct icon_px px;
    if (!ref_mask(r, rect[3] - rect[1], rect[2] - rect[0], (int16_t)A(c, 2), &px)) DONE(0);
    int hit = icon_hit_rect(&px, t[1] - rect[1], t[0] - rect[0], t[3] - rect[1], t[2] - rect[0]);
    icon_free(&px);
    DONE(hit);
}

BRIDGE(b_IconRefToRgn)
{
    REF_ARG(r, 4, invalidIconRefErr);
    if (!A(c, 0) || !A(c, 1)) DONE(paramErr);
    int16_t rect[4];
    qd_read_rect(A(c, 1), rect);
    struct icon_px px;
    struct qrgn out;
    qrgn_init(&out);
    int found = ref_mask(r, rect[3] - rect[1], rect[2] - rect[0], (int16_t)A(c, 2), &px);
    if (found) {
        icon_region(&px, rect[1], rect[0], &out);
        icon_free(&px);
        qd_rgn_write(A(c, 0), &out);
    }
    qrgn_free(&out);
    DONE(found ? noErr : noMaskFoundErr);
}

static int cg_mask(struct iref *r, uint32_t rect_address, int align, CGRect *rect, struct icon_px *out)
{
    read_cgrect(rect_address, rect);
    return ref_mask(r, (int)lround(rect->size.width), (int)lround(rect->size.height), align, out);
}

BRIDGE(b_IconRefContainsCGPoint)
{
    REF_ARG(r, 4, 0);
    if (!A(c, 0) || !A(c, 1)) DONE(0);
    float f[2];
    memcpy(f, g2h(A(c, 0)), 8);
    CGRect rect;
    struct icon_px px;
    if (!cg_mask(r, A(c, 1), (int16_t)A(c, 2), &rect, &px)) DONE(0);
    int x = (int)floor(f[0] - rect.origin.x), y = (int)floor(f[1] - rect.origin.y);
    int hit = icon_hit_point(&px, x, y);
    icon_free(&px);
    DONE(hit);
}

BRIDGE(b_IconRefIntersectsCGRect)
{
    REF_ARG(r, 4, 0);
    if (!A(c, 0) || !A(c, 1)) DONE(0);
    CGRect t, rect;
    read_cgrect(A(c, 0), &t);
    struct icon_px px;
    if (!cg_mask(r, A(c, 1), (int16_t)A(c, 2), &rect, &px)) DONE(0);
    t = CGRectStandardize(t);
    int left = (int)floor(t.origin.x - rect.origin.x), top = (int)floor(t.origin.y - rect.origin.y);
    int right = (int)ceil(t.origin.x + t.size.width - rect.origin.x), bottom = (int)ceil(t.origin.y + t.size.height - rect.origin.y);
    if (right <= left) right = left + 1;
    if (bottom <= top) bottom = top + 1;
    int hit = icon_hit_rect(&px, left, top, right, bottom);
    icon_free(&px);
    DONE(hit);
}

BRIDGE(b_IconRefToHIShape)
{
    REF_ARG(r, 3, 0);
    if (!A(c, 0)) DONE(0);
    CGRect rect;
    struct icon_px px;
    if (!cg_mask(r, A(c, 0), (int16_t)A(c, 1), &rect, &px)) DONE(0);
    HIMutableShapeRef shape = HIShapeCreateMutable();
    for (int y = 0; shape && y < px.h; ++y) {
        int run = -1;
        for (int x = 0; x <= px.w; ++x) {
            int on = x < px.w && px.alpha[y * px.w + x] >= 128;
            if (on && run < 0) run = x;
            if (!on && run >= 0) {
                CGRect cell = CGRectMake(rect.origin.x + run, rect.origin.y + y, x - run, 1);
                HIShapeUnionWithRect(shape, &cell);
                run = -1;
            }
        }
    }
    icon_free(&px);
    DONE(shape ? s32_cf_to_guest(shape) : 0);
}

static int known_volume(int16_t vref) { return vref == EMULATED_VOLUME || vref == ON_SYSTEM_DISK || vref == 0; }

BRIDGE(b_GetCustomIconsEnabled)
{
    if (!A(c, 1)) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    if (!known_volume((int16_t)A(c, 0))) {
        R32(c, (uint32_t)nsvErr);
        return;
    }
    gw8(A(c, 1), (uint8_t)custom_enabled());
    R32(c, noErr);
}

BRIDGE(b_SetCustomIconsEnabled)
{
    if (!known_volume((int16_t)A(c, 0))) {
        R32(c, (uint32_t)nsvErr);
        return;
    }
    custom_disabled = (uint8_t)A(c, 1) == 0;
    R32(c, noErr);
}

BRIDGE(b_GetIconRefFromComponent)
{
    int16_t family_id, res_file;
    if (!A(c, 1)) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    if (!qt_component_icon_family(A(c, 0), &family_id, &res_file)) {
        R32(c, (uint32_t)invalidComponentID);
        return;
    }
    pthread_mutex_lock(&lock);
    struct iref *r = NULL;
    if (family_id) {
        uint8_t *family;
        uint32_t size;
        if (family_from_file(res_file, family_id, &family, &size) == noErr) {
            r = data_ref(family, size);
            free(family);
        }
    }
    int32_t err = r ? noErr : get_icon_ref(kSystemIconsCreator, kGenericComponentIcon, &r);
    if (!err) put_ref(A(c, 1), r);
    DONE(err);
}

BRIDGE(b_FlushIconRefs) { R32(c, noErr); }

int icon_ref_retain(uint32_t value)
{
    pthread_mutex_lock(&lock);
    struct iref *r = ref_of(value);
    acquire(r);
    pthread_mutex_unlock(&lock);
    return r != NULL;
}

void icon_ref_release(uint32_t value)
{
    pthread_mutex_lock(&lock);
    release(ref_of(value));
    pthread_mutex_unlock(&lock);
}

uint32_t icon_ref_for_path(const char *path)
{
    uint32_t cell = gcalloc(1, 4), value = 0;
    if (!cell) return 0;
    pthread_mutex_lock(&lock);
    if (file_icon(path, cell, 0) == noErr) value = gr32(cell);
    pthread_mutex_unlock(&lock);
    gfree(cell);
    return value;
}

uint32_t icon_ref_for_type(uint32_t creator, uint32_t type)
{
    pthread_mutex_lock(&lock);
    struct iref *r = NULL;
    get_icon_ref(creator, type, &r);
    pthread_mutex_unlock(&lock);
    return r ? r->handle : 0;
}

CGImageRef icon_ref_image(uint32_t value, int side)
{
    pthread_mutex_lock(&lock);
    struct iref *r = ref_of(value);
    struct icon_px px;
    int ok = r && render_for(r, side, side, kAlignNone, kTransformNone, NULL, 32, NULL, 0, &px);
    pthread_mutex_unlock(&lock);
    return ok ? icon_px_image(&px) : NULL;
}

CGImageRef icon_menu_image(uint32_t type, uint32_t handle, int16_t number, uint8_t special)
{
    if (!handle && number > 0 && special != 0x1c) {
        int16_t id = (int16_t)(256 + number);
        if (special == 0x1e) return icon_handle_image('SICN', carbon_get_resource('SICN', id), 16, 16);
        if (special != 0x1d) {
            uint32_t arg = (uint32_t)(int32_t)id, cicn = guest("_GetCIcon", &arg, 1);
            if (cicn) {
                CGImageRef image = icon_handle_image('cicn', cicn, 0, 0);
                guest("_DisposeCIcon", &cicn, 1);
                if (image) return image;
            }
        }
        return icon_handle_image('ICON', carbon_get_resource('ICON', id), special == 0x1d ? 16 : 32, special == 0x1d ? 16 : 32);
    }
    if (!handle) return NULL;
    switch (type) {
    case kMenuIconType: return icon_handle_image('ICON', handle, 32, 32);
    case kMenuShrinkIconType: return icon_handle_image('ICON', handle, 16, 16);
    case kMenuSmallIconType: return icon_handle_image('SICN', handle, 16, 16);
    case kMenuColorIconType: return icon_handle_image('cicn', handle, 0, 0);
    case kMenuIconSuiteType: return icon_handle_image('suit', handle, 16, 16);
    case kMenuIconRefType: return icon_ref_image(handle, 16);
    case kMenuSystemIconSelectorType: {
        uint32_t ref = icon_ref_for_type(kSystemIconsCreator, handle);
        CGImageRef image = ref ? icon_ref_image(ref, 16) : NULL;
        icon_ref_release(ref);
        return image;
    }
    }
    return NULL;
}

static const struct bridge_def defs[] = {
    BFN("_AcquireIconRef", b_AcquireIconRef),
    BFN("_ReleaseIconRef", b_ReleaseIconRef),
    BFN("_GetIconRefOwners", b_GetIconRefOwners),
    BFN("_IsValidIconRef", b_IsValidIconRef),
    BFN("_GetIconRef", b_GetIconRef),
    BFN("_GetIconRefFromFile", b_GetIconRefFromFile),
    BFN("_GetIconRefFromFileInfo", b_GetIconRefFromFileInfo),
    BFN("_GetIconRefFromFolder", b_GetIconRefFromFolder),
    BFN("_GetIconRefFromTypeInfo", b_GetIconRefFromTypeInfo),
    BFN("_GetIconRefFromIconFamilyPtr", b_GetIconRefFromIconFamilyPtr),
    BFN("_GetIconRefFromComponent", b_GetIconRefFromComponent),
    BFN("_RegisterIconRefFromIconFamily", b_RegisterIconRefFromIconFamily),
    BFN("_RegisterIconRefFromResource", b_RegisterIconRefFromResource),
    BFN("_RegisterIconRefFromIconFile", b_RegisterIconRefFromIconFile),
    BFN("_RegisterIconRefFromFSRef", b_RegisterIconRefFromFSRef),
    BFN("_UnregisterIconRef", b_UnregisterIconRef),
    BFN("_UpdateIconRef", b_UpdateIconRef),
    BFN("_OverrideIconRef", b_OverrideIconRef),
    BFN("_OverrideIconRefFromResource", b_OverrideIconRefFromResource),
    BFN("_RemoveIconRefOverride", b_RemoveIconRefOverride),
    BFN("_CompositeIconRef", b_CompositeIconRef),
    BFN("_IsIconRefComposite", b_IsIconRefComposite),
    BFN("_GetIconRefVariant", b_GetIconRefVariant),
    BFN("_IsDataAvailableInIconRef", b_IsDataAvailableInIconRef),
    BFN("_GetIconSizesFromIconRef", b_GetIconSizesFromIconRef),
    BFN("_IconRefToIconFamily", b_IconRefToIconFamily),
    BFN("_IsIconRefMaskEmpty", b_IsIconRefMaskEmpty),
    BFN("_PlotIconRef", b_PlotIconRef),
    BFN("_PlotIconRefInContext", b_PlotIconRefInContext),
    BFN("_PtInIconRef", b_PtInIconRef),
    BFN("_RectInIconRef", b_RectInIconRef),
    BFN("_IconRefToRgn", b_IconRefToRgn),
    BFN("_IconRefContainsCGPoint", b_IconRefContainsCGPoint),
    BFN("_IconRefIntersectsCGRect", b_IconRefIntersectsCGRect),
    BFN("_IconRefToHIShape", b_IconRefToHIShape),
    BFN("_SetCustomIconsEnabled", b_SetCustomIconsEnabled),
    BFN("_GetCustomIconsEnabled", b_GetCustomIconsEnabled),
    BFN("_FlushIconRefs", b_FlushIconRefs),
    BFN("_FlushIconRefsByVolume", b_FlushIconRefs),
};

void icon_refs_register(void) { bridge_register(defs, sizeof(defs) / sizeof(defs[0])); }
