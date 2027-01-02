#include <CoreGraphics/CoreGraphics.h>

#include "qd_internal.h"
#include "cgdisplay.h"

#include <pthread.h>
#include <stdlib.h>

enum {
    colReqErr = -1,
    pmCourteous = 0,
    pmAnimated = 4,
    pmAllUpdates = 0xe000,
    kQDCursorBase = 0,
    gdDevType = 0,
    ramInit = 10,
    mainScreen = 11,
    allInit = 12,
    screenDevice = 13,
    screenActive = 15,
    ENTRY_PROTECTED = 0x8000,
};

uint8_t *s32_resource_stored(uint32_t type, int16_t id, uint32_t *size);
void qd_classic_rgb(int32_t value, uint16_t out[3]);

static pthread_mutex_t lock = PTHREAD_RECURSIVE_MUTEX_INITIALIZER;
static uint32_t next_seed = 1024;
static int16_t screen_res[2] = {72, 72};
static uint32_t qd_colors_handle;

static void read_rgb(uint32_t address, uint16_t out[3])
{
    for (int k = 0; k < 3; ++k) out[k] = gr16(address + 2 * (uint32_t)k);
}

static void write_rgb(uint32_t address, const uint16_t in[3])
{
    for (int k = 0; k < 3; ++k) gw16(address + 2 * (uint32_t)k, in[k]);
}

static uint32_t call_lookup(const char *name)
{
    uint32_t fn = bridge_lookup(name);
    return fn ? (uint32_t)cpu_call(fn, NULL, 0) : 0;
}

static uint32_t main_device(void) { return call_lookup("_GetMainDevice"); }
static uint32_t current_device(void) { return call_lookup("_GetGDevice"); }

uint32_t qd_new_seed(void)
{
    pthread_mutex_lock(&lock);
    uint32_t seed = ++next_seed;
    pthread_mutex_unlock(&lock);
    return seed;
}

static uint32_t new_table(int entries, uint32_t seed)
{
    uint32_t h = s32_handle_new(8 + 8 * (uint32_t)(entries > 0 ? entries : 0), 1);
    if (!h) return 0;
    uint32_t t = gr32(h);
    gw32(t, seed);
    gw16(t + 6, (uint16_t)(entries - 1));
    for (int k = 0; k < entries; ++k) gw16(t + 8 + 8 * (uint32_t)k, (uint16_t)k);
    return h;
}

static void set_entry(uint32_t table, int k, uint16_t r, uint16_t g, uint16_t b)
{
    uint32_t e = gr32(table) + 8 + 8 * (uint32_t)k;
    gw16(e + 2, r);
    gw16(e + 4, g);
    gw16(e + 6, b);
}

static const uint16_t four_bit[16][3] = {
    {0xffff, 0xffff, 0xffff}, {0xfc00, 0xf37d, 0x052f}, {0xffff, 0x648a, 0x028c}, {0xdd6b, 0x08c2, 0x06a2},
    {0xf2d7, 0x0856, 0x84ec}, {0x46e3, 0x0000, 0xa53e}, {0x0000, 0x0000, 0xd400}, {0x0241, 0xab54, 0xeaff},
    {0x1f21, 0xb793, 0x1431}, {0x0000, 0x64af, 0x11b0}, {0x5600, 0x2c9d, 0x0524}, {0x90d7, 0x7160, 0x3a34},
    {0xc000, 0xc000, 0xc000}, {0x8000, 0x8000, 0x8000}, {0x4000, 0x4000, 0x4000}, {0x0000, 0x0000, 0x0000},
};

/* the system's own tables are device tables: an entry's place is its index and its value field is 0 */
static uint32_t device_ordered(uint32_t h)
{
    uint32_t size = s32_handle_size(h);
    if (!h || s32_handle_resize(h, size + 8)) return h;
    uint32_t t = gr32(h);
    memset(g2h(t + size), 0, 8);
    gw16(t + 4, 0x8000);
    for (uint32_t at = 8; at < size; at += 8) gw16(t + at, 0);
    return h;
}

uint32_t qd_standard_table(int id)
{
    if (id >= 65 && id <= 72) id -= 64;
    int gray = id > 32, depth = gray ? id - 32 : id;
    if (depth != 1 && depth != 2 && depth != 4 && depth != 8) return 0;
    if (depth == 8) {
        uint32_t h = qd_copy_handle(qt_standard_ctab(gray));
        if (!h) return 0;
        gw32(gr32(h), (uint32_t)id);
        gw16(gr32(h) + 4, 0x8000);
        return gray ? h : device_ordered(h);
    }
    int n = 1 << depth;
    uint32_t h = new_table(n, (uint32_t)(depth < 4 ? depth : id));
    if (!h) return 0;
    gw16(gr32(h) + 4, 0x8000);
    if (gray || depth == 1) {
        for (int k = 0; k < n; ++k) {
            uint16_t v = (uint16_t)(65535 - (uint32_t)k * 65535 / (uint32_t)(n - 1));
            set_entry(h, k, v, v, v);
        }
    } else if (depth == 2) {
        set_entry(h, 0, 0xffff, 0xffff, 0xffff);
        set_entry(h, 1, 0xacac, 0xacac, 0xacac);
        set_entry(h, 2, 0x5555, 0x5555, 0x5555);
        set_entry(h, 3, 0, 0, 0);
    } else {
        for (int k = 0; k < 16; ++k) set_entry(h, k, four_bit[k][0], four_bit[k][1], four_bit[k][2]);
    }
    return gray ? h : device_ordered(h);
}

uint32_t qd_copy_handle(uint32_t from)
{
    uint32_t size = s32_handle_size(from);
    if (!from || !gr32(from)) return 0;
    uint32_t h = s32_handle_new(size, 0);
    if (h && size) memcpy(g2h(gr32(h)), g2h(gr32(from)), size);
    return h;
}

static uint32_t table_from_resource(int id)
{
    uint32_t size = 0;
    uint8_t *p = s32_resource_stored('clut', (int16_t)id, &size);
    int entries = p && size >= 8 ? (int16_t)qt_be16(p + 6) + 1 : -1;
    uint32_t h = entries < 0 || 8 + 8 * (uint32_t)entries > size ? 0 : new_table(entries, qt_be32(p));
    if (!h) {
        free(p);
        return 0;
    }
    uint32_t t = gr32(h);
    gw16(t + 4, qt_be16(p + 4));
    for (int k = 0; k < entries; ++k) {
        const uint8_t *e = p + 8 + 8 * k;
        for (int j = 0; j < 4; ++j) gw16(t + 8 + 8 * (uint32_t)k + 2 * (uint32_t)j, qt_be16(e + 2 * j));
    }
    free(p);
    return h;
}

BRIDGE(b_GetCTable)
{
    int id = (int16_t)A(c, 0);
    uint32_t h = qd_standard_table(id);
    R32(c, h ? h : table_from_resource(id));
}

BRIDGE(b_DisposeCTable) { s32_handle_dispose(A(c, 0)); }
BRIDGE(b_GetCTSeed) { R32(c, qd_new_seed()); }

BRIDGE(b_CTabChanged)
{
    if (A(c, 0) && gr32(A(c, 0))) gw32(gr32(A(c, 0)), qd_new_seed());
}

static uint32_t device_table(uint32_t gd)
{
    if (!gd || !gr32(gd)) return 0;
    uint32_t pm = gr32(gr32(gd) + 22);
    if (!pm || !gr32(pm)) return 0;
    if (gr16(gr32(pm) + 32) >= 16) return 0;
    uint32_t t = gr32(gr32(pm) + 42);
    return t && gr32(t) ? t : 0;
}

static int device_pixels(uint32_t gd, struct qt_pixels *px)
{
    memset(px, 0, sizeof(*px));
    if (!gd || !gr32(gd)) return 0;
    uint32_t pm = gr32(gr32(gd) + 22);
    if (!pm || !gr32(pm)) return 0;
    px->format = gr32(gr32(pm) + 38);
    if (!qd_format_bits(px->format)) {
        int depth = gr16(gr32(pm) + 32);
        px->format = depth == 32 ? k32ARGBPixelFormat : depth == 16 ? k16BE555PixelFormat : (uint32_t)depth;
    }
    px->ctab = gr32(gr32(pm) + 42);
    return 1;
}

struct proc_link {
    uint32_t device, proc;
    int complement;
    struct proc_link *next;
};

static struct proc_link *procs;

static void add_proc(uint32_t proc, int complement)
{
    uint32_t gd = current_device();
    if (!proc) return;
    struct proc_link *l = calloc(1, sizeof(*l));
    l->device = gd;
    l->proc = proc;
    l->complement = complement;
    pthread_mutex_lock(&lock);
    l->next = procs;
    procs = l;
    pthread_mutex_unlock(&lock);
}

static void del_proc(uint32_t proc, int complement)
{
    uint32_t gd = current_device();
    pthread_mutex_lock(&lock);
    for (struct proc_link **l = &procs; *l; l = &(*l)->next) {
        if ((*l)->device == gd && (*l)->proc == proc && (*l)->complement == complement) {
            struct proc_link *gone = *l;
            *l = gone->next;
            free(gone);
            break;
        }
    }
    pthread_mutex_unlock(&lock);
}

static int matched_by_proc(const uint16_t rgb[3], uint32_t *index)
{
    uint32_t gd = current_device();
    uint32_t scratch = 0;
    int found = 0;
    pthread_mutex_lock(&lock);
    for (struct proc_link *l = procs; l && !found; l = l->next) {
        if (l->device != gd || l->complement) continue;
        if (!scratch) scratch = gcalloc(1, 12);
        write_rgb(scratch, rgb);
        gw32(scratch + 8, 0);
        uint32_t args[2] = {scratch, scratch + 8};
        if ((uint8_t)cpu_call(l->proc, args, 2)) {
            *index = gr32(scratch + 8);
            found = 1;
        }
    }
    pthread_mutex_unlock(&lock);
    if (scratch) gfree(scratch);
    return found;
}

static uint32_t color_to_index(const uint16_t rgb[3])
{
    uint32_t gd = current_device(), table = device_table(gd);
    if (!table) {
        struct qt_pixels px;
        if (!device_pixels(gd, &px)) px.format = k32ARGBPixelFormat;
        uint32_t v = qd_px_from_rgb(&px, rgb);
        return qd_px_bits(&px) >= 24 ? v & 0x00ffffff : v;
    }
    uint32_t index;
    if (matched_by_proc(rgb, &index)) return index;
    return qd_table_match(table, rgb, 4);
}

BRIDGE(b_Color2Index)
{
    uint16_t rgb[3] = {0, 0, 0};
    if (A(c, 0)) read_rgb(A(c, 0), rgb);
    R32(c, color_to_index(rgb));
}

BRIDGE(b_Index2Color)
{
    if (!A(c, 1)) return;
    uint32_t gd = current_device(), table = device_table(gd);
    uint16_t rgb[3] = {0, 0, 0};
    if (!table) {
        struct qt_pixels px;
        if (!device_pixels(gd, &px)) px.format = k32ARGBPixelFormat;
        qd_px_rgb(&px, A(c, 0), rgb);
    } else if ((int)A(c, 0) >= 0 && (int)A(c, 0) < qd_ctab_size(table)) {
        read_rgb(gr32(table) + 8 + 8 * A(c, 0) + 2, rgb);
    }
    write_rgb(A(c, 1), rgb);
}

BRIDGE(b_InvertColor)
{
    uint32_t color = A(c, 0);
    if (!color) return;
    uint32_t gd = current_device();
    int done = 0;
    pthread_mutex_lock(&lock);
    for (struct proc_link *l = procs; l && !done; l = l->next) {
        if (l->device != gd || !l->complement) continue;
        uint32_t args[1] = {color};
        done = (uint8_t)cpu_call(l->proc, args, 1) != 0;
    }
    pthread_mutex_unlock(&lock);
    if (done) return;
    uint16_t rgb[3];
    read_rgb(color, rgb);
    for (int k = 0; k < 3; ++k) rgb[k] = (uint16_t)~rgb[k];
    write_rgb(color, rgb);
}

BRIDGE(b_RealColor)
{
    uint16_t rgb[3] = {0, 0, 0};
    if (A(c, 0)) read_rgb(A(c, 0), rgb);
    uint32_t gd = current_device(), table = device_table(gd);
    if (!table) {
        R32(c, 1);
        return;
    }
    int res = (int16_t)gr16(gr32(gd) + 10);
    if (res <= 0 || res > 16) res = 4;
    uint16_t mask = (uint16_t)(0xffff << (16 - res));
    int size = qd_ctab_size(table), found = 0;
    for (int k = 0; k < size && !found; ++k) {
        uint16_t e[3];
        read_rgb(gr32(table) + 8 + 8 * (uint32_t)k + 2, e);
        found = (e[0] & mask) == (rgb[0] & mask) && (e[1] & mask) == (rgb[1] & mask) && (e[2] & mask) == (rgb[2] & mask);
    }
    R32(c, (uint32_t)found);
}

BRIDGE(b_GetSubTable)
{
    uint32_t colors = A(c, 0), target = A(c, 2);
    if (!colors || !gr32(colors)) return;
    if (!target && !device_table(current_device())) {
        qd_set_error(cDevErr);
        return;
    }
    int n = qd_ctab_size(colors);
    for (int k = 0; k < n; ++k) {
        uint32_t e = gr32(colors) + 8 + 8 * (uint32_t)k;
        uint16_t rgb[3];
        read_rgb(e + 2, rgb);
        uint32_t index = target && gr32(target) ? qd_table_match(target, rgb, 4) : color_to_index(rgb);
        gw16(e, (uint16_t)index);
    }
}

BRIDGE(b_MakeITable)
{
    uint32_t table = A(c, 0), itab = A(c, 1);
    int res = (int16_t)A(c, 2);
    if (!table) table = device_table(current_device());
    if (!itab && current_device() && gr32(current_device())) itab = gr32(gr32(current_device()) + 6);
    if (res < 3) res = 3;
    if (res > 5) res = 5;
    if (!table || !gr32(table) || !itab) {
        qd_set_error(cDevErr);
        return;
    }
    uint32_t cells = 1u << (3 * res);
    if (s32_handle_resize(itab, 6 + cells)) {
        qd_set_error(cNoMemErr);
        return;
    }
    uint32_t base = gr32(itab);
    gw32(base, gr32(gr32(table)));
    gw16(base + 4, (uint16_t)res);
    uint32_t step = 1u << (16 - res);
    for (uint32_t cell = 0; cell < cells; ++cell) {
        uint32_t r = cell >> (2 * res), g = (cell >> res) & ((1u << res) - 1), b = cell & ((1u << res) - 1);
        uint16_t rgb[3] = {(uint16_t)(r * step + step / 2), (uint16_t)(g * step + step / 2), (uint16_t)(b * step + step / 2)};
        gw8(base + 6 + cell, (uint8_t)qd_table_match(table, rgb, res));
    }
    qd_set_error(noErr);
}

BRIDGE(b_AddSearch) { add_proc(A(c, 0), 0); }
BRIDGE(b_AddComp) { add_proc(A(c, 0), 1); }
BRIDGE(b_DelSearch) { del_proc(A(c, 0), 0); }
BRIDGE(b_DelComp) { del_proc(A(c, 0), 1); }

BRIDGE(b_SetClientID)
{
    uint32_t gd = current_device();
    if (gd && gr32(gd)) gw16(gr32(gd) + 2, (uint16_t)A(c, 0));
}

static uint32_t indexed_table(void)
{
    uint32_t table = device_table(current_device());
    if (!table) qd_set_error(cDevErr);
    return table;
}

static void own_entry(int index, int protect, int flag)
{
    uint32_t table = indexed_table();
    if (!table) return;
    if (index < 0 || index >= qd_ctab_size(table)) {
        qd_set_error(cRangeErr);
        return;
    }
    uint32_t e = gr32(table) + 8 + 8 * (uint32_t)index;
    int32_t err = protect && gr16(e) ? cProtectErr : noErr;
    gw16(e, (uint16_t)((gr16(gr32(current_device()) + 2) & 0xff) << 8 | (protect && flag ? ENTRY_PROTECTED : 0)));
    gw32(gr32(table), qd_new_seed());
    qd_set_error(err);
}

BRIDGE(b_ProtectEntry) { own_entry((int16_t)A(c, 0), 1, (uint8_t)A(c, 1)); }
BRIDGE(b_ReserveEntry) { own_entry((int16_t)A(c, 0), 0, (uint8_t)A(c, 1)); }

BRIDGE(b_SetEntries)
{
    uint32_t table = indexed_table();
    int start = (int16_t)A(c, 0), count = (int16_t)A(c, 1) + 1;
    uint32_t specs = A(c, 2);
    if (!table || !specs) return;
    int size = qd_ctab_size(table);
    int32_t err = noErr;
    for (int k = 0; k < count; ++k) {
        uint32_t spec = specs + 8 * (uint32_t)k;
        int index = start == -1 ? (int16_t)gr16(spec) : start + k;
        if (index < 0 || index >= size) {
            err = cRangeErr;
            continue;
        }
        uint32_t e = gr32(table) + 8 + 8 * (uint32_t)index;
        if (gr16(e) & ENTRY_PROTECTED) continue;
        memcpy(g2h(e + 2), g2h(spec + 2), 6);
    }
    gw32(gr32(table), qd_new_seed());
    qd_set_error(err);
}

BRIDGE(b_SaveEntries)
{
    uint32_t src = A(c, 0) ? A(c, 0) : device_table(current_device()), result = A(c, 1), list = A(c, 2);
    if (!src || !gr32(src) || !result || !list) {
        qd_set_error(cDevErr);
        return;
    }
    int n = (int16_t)gr16(list) + 1, size = qd_ctab_size(src);
    if (n < 0) n = 0;
    if (s32_handle_resize(result, 8 + 8 * (uint32_t)n)) return;
    uint32_t t = gr32(result);
    gw32(t, gr32(gr32(src)));
    gw16(t + 4, gr16(gr32(src) + 4));
    gw16(t + 6, (uint16_t)(n - 1));
    int32_t err = noErr;
    for (int k = 0; k < n; ++k) {
        uint32_t req = list + 2 + 2 * (uint32_t)k;
        int index = (int16_t)gr16(req);
        if (index < 0 || index >= size) {
            gw16(req, (uint16_t)colReqErr);
            err = colReqErr;
            continue;
        }
        memcpy(g2h(t + 8 + 8 * (uint32_t)k), g2h(gr32(src) + 8 + 8 * (uint32_t)index), 8);
    }
    qd_set_error(err);
}

BRIDGE(b_RestoreEntries)
{
    uint32_t src = A(c, 0), dst = A(c, 1) ? A(c, 1) : device_table(current_device()), list = A(c, 2);
    if (!src || !gr32(src) || !dst || !gr32(dst) || !list) {
        qd_set_error(cDevErr);
        return;
    }
    int n = (int16_t)gr16(list) + 1, size = qd_ctab_size(dst), have = qd_ctab_size(src);
    int32_t err = noErr;
    for (int k = 0; k < n && k < have; ++k) {
        uint32_t req = list + 2 + 2 * (uint32_t)k;
        int index = (int16_t)gr16(req);
        if (index < 0 || index >= size) {
            gw16(req, (uint16_t)colReqErr);
            err = colReqErr;
            continue;
        }
        memcpy(g2h(gr32(dst) + 8 + 8 * (uint32_t)index + 2), g2h(gr32(src) + 8 + 8 * (uint32_t)k + 2), 6);
    }
    qd_set_error(err);
}

static int is_main(uint32_t gd) { return gd && gd == main_device(); }

BRIDGE(b_GetMaxDevice) { R32(c, main_device()); }

BRIDGE(b_NewGDevice)
{
    uint32_t gd = s32_handle_new(GDEVICE_RECORD_SIZE, 1);
    if (!gd) {
        R32(c, 0);
        return;
    }
    uint32_t d = gr32(gd);
    int32_t mode = (int32_t)A(c, 1);
    gw16(d, (uint16_t)A(c, 0));
    gw16(d + 4, 0);
    gw16(d + 20, (uint16_t)(mode == 128 || mode == -1 ? 0 : 1 << gdDevType));
    uint32_t pm = s32_handle_new(PIXMAP_RECORD_SIZE, 1), itab = s32_handle_new(6, 1);
    if (pm) gw32(gr32(pm) + 42, new_table(0, qd_new_seed()));
    gw32(d + 22, pm);
    gw32(d + 6, itab);
    gw32(d + 42, mode == -1 ? INT32_MAX : (uint32_t)mode);
    R32(c, gd);
}

BRIDGE(b_DisposeGDevice)
{
    uint32_t gd = A(c, 0);
    if (!gd || !gr32(gd) || is_main(gd)) return;
    uint32_t pm = gr32(gr32(gd) + 22);
    if (pm && gr32(pm)) s32_handle_dispose(gr32(gr32(pm) + 42));
    s32_handle_dispose(pm);
    s32_handle_dispose(gr32(gr32(gd) + 6));
    s32_handle_dispose(gd);
}

BRIDGE(b_SetDeviceAttribute)
{
    uint32_t gd = A(c, 0);
    int bit = (int16_t)A(c, 1) & 15;
    if (!gd || !gr32(gd) || is_main(gd)) return;
    uint16_t flags = gr16(gr32(gd) + 20);
    if ((uint8_t)A(c, 2)) flags |= (uint16_t)(1 << bit);
    else flags &= (uint16_t) ~(1 << bit);
    gw16(gr32(gd) + 20, flags);
}

BRIDGE(b_DeviceLoop)
{
    uint32_t rgn = A(c, 0), proc = A(c, 1), data = A(c, 2), gd = main_device();
    if (!proc || !gd || !gr32(gd)) return;
    int16_t box[4], screen[4];
    if (rgn) qt_region_bounds(rgn, box);
    else memset(box, 0, sizeof(box));
    int dh, dv;
    qd_global_offset(qt_current_port(), &dh, &dv);
    qd_read_rect(gr32(gd) + 34, screen);
    int top = box[0] + dv, left = box[1] + dh, bottom = box[2] + dv, right = box[3] + dh;
    if (bottom <= top || right <= left || top >= screen[2] || left >= screen[3] || bottom <= screen[0] || right <= screen[1])
        return;
    uint32_t args[4] = {32, gr16(gr32(gd) + 20), gd, data};
    cpu_call(proc, args, 4);
}

BRIDGE(b_ScreenRes)
{
    if (A(c, 0)) gw16(A(c, 0), 72);
    if (A(c, 1)) gw16(A(c, 1), 72);
}

BRIDGE(b_LMGetScrHRes) { R32(c, (uint32_t)(int32_t)screen_res[0]); }
BRIDGE(b_LMGetScrVRes) { R32(c, (uint32_t)(int32_t)screen_res[1]); }
BRIDGE(b_LMSetScrHRes) { screen_res[0] = (int16_t)A(c, 0); }
BRIDGE(b_LMSetScrVRes) { screen_res[1] = (int16_t)A(c, 0); }
BRIDGE(b_LMGetMainDevice) { R32(c, main_device()); }
BRIDGE(b_LMGetTheGDevice) { R32(c, current_device()); }

BRIDGE(b_LMSetTheGDevice)
{
    uint32_t fn = bridge_lookup("_SetGDevice");
    uint32_t args[1] = {A(c, 0)};
    if (fn) cpu_call(fn, args, 1);
}

BRIDGE(b_LMGetQDColors)
{
    pthread_mutex_lock(&lock);
    if (!qd_colors_handle) {
        qd_colors_handle = new_table(8, 0);
        static const int classic[8] = {33, 69, 137, 205, 273, 341, 409, 30};
        for (int k = 0; qd_colors_handle && k < 8; ++k) {
            uint16_t rgb[3];
            qd_classic_rgb(classic[k], rgb);
            set_entry(qd_colors_handle, k, rgb[0], rgb[1], rgb[2]);
        }
    }
    uint32_t h = qd_colors_handle;
    pthread_mutex_unlock(&lock);
    R32(c, h);
}

BRIDGE(b_LMSetQDColors) { qd_colors_handle = A(c, 0); }

BRIDGE(b_QDGetCGDirectDisplayID) { R32(c, is_main(A(c, 0)) ? s32_shown_main_display() : 0); }

static int device_depth(uint32_t gd)
{
    if (!gd || !gr32(gd)) return 0;
    uint32_t pm = gr32(gr32(gd) + 22);
    return pm && gr32(pm) ? (int16_t)gr16(gr32(pm) + 32) : 0;
}

BRIDGE(b_SetDepth) { R32(c, (int16_t)A(c, 1) == device_depth(A(c, 0)) ? noErr : (uint32_t)cDepthErr); }

BRIDGE(b_HasDepth)
{
    int depth = (int16_t)A(c, 1);
    R32(c, depth == device_depth(A(c, 0)) ? (uint32_t)depth : 0);
}

BRIDGE(b_NoOp) { (void)c; }

BRIDGE(b_OffscreenVersion) { R32(c, 0x200); }
BRIDGE(b_PMgrVersion) { R32(c, 0x0203); }
BRIDGE(b_ReturnFirst) { R32(c, A(c, 0)); }

enum { PALETTE_HEADER = 16, PALETTE_ENTRY = 16 };
static const uint32_t DEFAULT_PALETTE = 0xffffffffu;

struct attached {
    uint32_t window, palette;
    struct attached *next;
};

static struct attached *attached;

static int palette_entries(uint32_t p) { return p && gr32(p) ? (int16_t)gr16(gr32(p)) : 0; }

static uint32_t palette_entry(uint32_t p, int k) { return gr32(p) + PALETTE_HEADER + PALETTE_ENTRY * (uint32_t)k; }

static int palette_resize(uint32_t p, int n)
{
    if (!p || n < 0) return 0;
    int old = palette_entries(p);
    if (s32_handle_resize(p, PALETTE_HEADER + PALETTE_ENTRY * (uint32_t)n)) return 0;
    for (int k = old; k < n; ++k) memset(g2h(palette_entry(p, k)), 0, PALETTE_ENTRY);
    gw16(gr32(p), (uint16_t)n);
    return 1;
}

static void set_palette_entry(uint32_t p, int k, const uint16_t rgb[3], int usage, int tolerance)
{
    uint32_t e = palette_entry(p, k);
    write_rgb(e, rgb);
    gw16(e + 6, (uint16_t)usage);
    gw16(e + 8, (uint16_t)tolerance);
}

BRIDGE(b_NewPalette)
{
    int n = (int16_t)A(c, 0);
    uint32_t ctab = A(c, 1);
    if (n < 0) n = 0;
    uint32_t p = s32_handle_new(PALETTE_HEADER + PALETTE_ENTRY * (uint32_t)n, 1);
    if (!p) {
        R32(c, 0);
        return;
    }
    gw16(gr32(p), (uint16_t)n);
    gw16(gr32(p) + 2, pmAllUpdates);
    int from = ctab && gr32(ctab) ? qd_ctab_size(ctab) : 0;
    for (int k = 0; k < n; ++k) {
        uint16_t rgb[3] = {0, 0, 0};
        if (k < from) read_rgb(gr32(ctab) + 8 + 8 * (uint32_t)k + 2, rgb);
        set_palette_entry(p, k, rgb, (int16_t)A(c, 2), (int16_t)A(c, 3));
    }
    R32(c, p);
}

static uint32_t palette_from_resource(int16_t id)
{
    uint32_t size = 0, p = 0;
    uint8_t *src = s32_resource_stored('pltt', id, &size);
    int n = src && size >= PALETTE_HEADER ? (int16_t)qt_be16(src) : -1;
    if (n >= 0 && PALETTE_HEADER + PALETTE_ENTRY * (uint32_t)n <= size)
        p = s32_handle_new(PALETTE_HEADER + PALETTE_ENTRY * (uint32_t)n, 1);
    if (p) {
        gw16(gr32(p), (uint16_t)n);
        gw16(gr32(p) + 2, pmAllUpdates);
    }
    for (int k = 0; p && k < n; ++k) {
        const uint8_t *e = src + PALETTE_HEADER + PALETTE_ENTRY * k;
        uint16_t rgb[3] = {qt_be16(e), qt_be16(e + 2), qt_be16(e + 4)};
        set_palette_entry(p, k, rgb, (int16_t)qt_be16(e + 6), (int16_t)qt_be16(e + 8));
    }
    free(src);
    return p;
}

BRIDGE(b_GetNewPalette) { R32(c, palette_from_resource((int16_t)A(c, 0))); }

BRIDGE(b_DisposePalette)
{
    uint32_t p = A(c, 0);
    pthread_mutex_lock(&lock);
    for (struct attached **a = &attached; *a;) {
        if ((*a)->palette == p) {
            struct attached *gone = *a;
            *a = gone->next;
            free(gone);
        } else {
            a = &(*a)->next;
        }
    }
    pthread_mutex_unlock(&lock);
    s32_handle_dispose(p);
}

uint32_t s32_window_for_port(uint32_t port_ref);

static uint32_t palette_key(uint32_t window)
{
    uint32_t w = window == DEFAULT_PALETTE ? 0 : s32_window_for_port(window);
    return w ? w : window;
}

static void attach(uint32_t window, uint32_t palette)
{
    uint32_t key = palette_key(window);
    pthread_mutex_lock(&lock);
    struct attached *a = attached;
    while (a && a->window != key) a = a->next;
    if (!a) {
        a = calloc(1, sizeof(*a));
        a->window = key;
        a->next = attached;
        attached = a;
    }
    a->palette = palette;
    pthread_mutex_unlock(&lock);
}

static uint32_t attached_palette(uint32_t window)
{
    uint32_t key = palette_key(window);
    pthread_mutex_lock(&lock);
    struct attached *a = attached;
    while (a && a->window != key) a = a->next;
    uint32_t p = a ? a->palette : 0;
    pthread_mutex_unlock(&lock);
    return p;
}

BRIDGE(b_SetPalette)
{
    attach(A(c, 0), A(c, 1));
    if (A(c, 1) && gr32(A(c, 1))) gw16(gr32(A(c, 1)) + 2, (uint8_t)A(c, 2) ? pmAllUpdates : 0x8000);
}

BRIDGE(b_NSetPalette)
{
    attach(A(c, 0), A(c, 1));
    if (A(c, 1) && gr32(A(c, 1))) gw16(gr32(A(c, 1)) + 2, (uint16_t)A(c, 2));
}

/* The application's 'pltt' resource 0 is its default palette until it sets another. */
static uint32_t application_palette(void)
{
    static int looked;
    uint32_t p = attached_palette(DEFAULT_PALETTE);
    if (p || looked) return p;
    looked = 1;
    if ((p = palette_from_resource(0))) attach(DEFAULT_PALETTE, p);
    return p;
}

static uint32_t default_palette(void)
{
    static uint32_t made;
    uint32_t p = application_palette();
    if (p) return p;
    pthread_mutex_lock(&lock);
    if (!made && (made = s32_handle_new(PALETTE_HEADER + PALETTE_ENTRY * 2, 1))) {
        gw16(gr32(made), 2);
        gw16(gr32(made) + 2, pmAllUpdates);
        set_palette_entry(made, 0, (const uint16_t[3]){0xffff, 0xffff, 0xffff}, pmCourteous, 0);
        set_palette_entry(made, 1, (const uint16_t[3]){0x0101, 0x0101, 0x0101}, pmCourteous, 0);
    }
    pthread_mutex_unlock(&lock);
    return made;
}

BRIDGE(b_GetPalette) { R32(c, A(c, 0) == DEFAULT_PALETTE ? default_palette() : attached_palette(A(c, 0))); }

BRIDGE(b_CopyPalette)
{
    uint32_t src = A(c, 0), dst = A(c, 1);
    int from = (int16_t)A(c, 2), to = (int16_t)A(c, 3), length = (int16_t)A(c, 4);
    if (!src || !dst || !gr32(src) || !gr32(dst) || from < 0 || to < 0 || length <= 0) return;
    int have = palette_entries(src);
    if (from + length > have) length = have - from;
    if (length <= 0) return;
    if (to + length > palette_entries(dst) && !palette_resize(dst, to + length)) return;
    memmove(g2h(palette_entry(dst, to)), g2h(palette_entry(src, from)), PALETTE_ENTRY * (size_t)length);
}

BRIDGE(b_ResizePalette)
{
    uint32_t p = A(c, 0);
    int n = (int16_t)A(c, 1), old = palette_entries(p);
    if (!palette_resize(p, n)) return;
    uint16_t black[3] = {0, 0, 0};
    for (int k = old; k < n; ++k) set_palette_entry(p, k, black, pmCourteous, 0);
}

static int entry_ok(uint32_t p, int k) { return p && gr32(p) && k >= 0 && k < palette_entries(p); }

BRIDGE(b_GetEntryColor)
{
    int k = (int16_t)A(c, 1);
    if (!entry_ok(A(c, 0), k) || !A(c, 2)) return;
    memcpy(g2h(A(c, 2)), g2h(palette_entry(A(c, 0), k)), 6);
}

BRIDGE(b_SetEntryColor)
{
    int k = (int16_t)A(c, 1);
    if (!entry_ok(A(c, 0), k) || !A(c, 2)) return;
    memcpy(g2h(palette_entry(A(c, 0), k)), g2h(A(c, 2)), 6);
}

BRIDGE(b_GetEntryUsage)
{
    int k = (int16_t)A(c, 1);
    if (!entry_ok(A(c, 0), k)) return;
    uint32_t e = palette_entry(A(c, 0), k);
    if (A(c, 2)) gw16(A(c, 2), gr16(e + 6));
    if (A(c, 3)) gw16(A(c, 3), gr16(e + 8));
}

BRIDGE(b_SetEntryUsage)
{
    int k = (int16_t)A(c, 1);
    if (!entry_ok(A(c, 0), k)) return;
    uint32_t e = palette_entry(A(c, 0), k);
    gw16(e + 6, (uint16_t)A(c, 2));
    gw16(e + 8, (uint16_t)A(c, 3));
}

BRIDGE(b_CTab2Palette)
{
    uint32_t ctab = A(c, 0), p = A(c, 1);
    if (!ctab || !gr32(ctab) || !p) return;
    int n = qd_ctab_size(ctab);
    if (!palette_resize(p, n)) return;
    for (int k = 0; k < n; ++k) {
        uint16_t rgb[3];
        read_rgb(gr32(ctab) + 8 + 8 * (uint32_t)k + 2, rgb);
        set_palette_entry(p, k, rgb, (int16_t)A(c, 2), (int16_t)A(c, 3));
    }
}

BRIDGE(b_Palette2CTab)
{
    uint32_t p = A(c, 0), ctab = A(c, 1);
    if (!p || !gr32(p) || !ctab) return;
    int n = palette_entries(p);
    if (s32_handle_resize(ctab, 8 + 8 * (uint32_t)n)) return;
    uint32_t t = gr32(ctab);
    gw32(t, qd_new_seed());
    gw16(t + 4, 0);
    gw16(t + 6, (uint16_t)(n - 1));
    for (int k = 0; k < n; ++k) {
        uint32_t e = t + 8 + 8 * (uint32_t)k;
        gw16(e, (uint16_t)k);
        memcpy(g2h(e + 2), g2h(palette_entry(p, k)), 6);
    }
}

static uint32_t current_palette(void)
{
    uint32_t port = qt_current_port(), p = attached_palette(port);
    if (!p) p = application_palette();
    return p || !s32_window_for_port(port) ? p : default_palette();
}

static void pm_color(int k, int background)
{
    uint32_t p = current_palette();
    uint16_t rgb[3] = {0, 0, 0};
    if (!p) return;
    if (entry_ok(p, k)) read_rgb(palette_entry(p, k), rgb);
    qd_port_set_rgb(qd_current_rec(), background, rgb);
}

BRIDGE(b_PmForeColor) { pm_color((int16_t)A(c, 0), 0); }
BRIDGE(b_PmBackColor) { pm_color((int16_t)A(c, 0), 1); }

BRIDGE(b_Entry2Index)
{
    uint32_t p = current_palette();
    int k = (int16_t)A(c, 0);
    uint16_t rgb[3];
    if (!entry_ok(p, k)) {
        R32(c, 0);
        return;
    }
    read_rgb(palette_entry(p, k), rgb);
    R32(c, color_to_index(rgb));
}

static void save_color(uint32_t spec, int background)
{
    if (!spec) return;
    uint16_t rgb[3];
    if (background) qd_port_bk_rgb(qd_current_rec(), rgb);
    else qd_port_fg_rgb(qd_current_rec(), rgb);
    gw16(spec, 0);
    write_rgb(spec + 2, rgb);
}

static void restore_color(uint32_t spec, int background)
{
    if (!spec) return;
    uint16_t rgb[3];
    read_rgb(spec + 2, rgb);
    qd_port_set_rgb(qd_current_rec(), background, rgb);
}

BRIDGE(b_SaveFore) { save_color(A(c, 0), 0); }
BRIDGE(b_SaveBack) { save_color(A(c, 0), 1); }
BRIDGE(b_RestoreFore) { restore_color(A(c, 0), 0); }
BRIDGE(b_RestoreBack) { restore_color(A(c, 0), 1); }

static int animates(uint32_t p, int k) { return entry_ok(p, k) && gr16(palette_entry(p, k) + 6) & pmAnimated; }

BRIDGE(b_AnimateEntry)
{
    uint32_t p = attached_palette(A(c, 0));
    int k = (int16_t)A(c, 1);
    if (animates(p, k) && A(c, 2)) memcpy(g2h(palette_entry(p, k)), g2h(A(c, 2)), 6);
}

BRIDGE(b_AnimatePalette)
{
    uint32_t p = attached_palette(A(c, 0)), ctab = A(c, 1);
    int src = (int16_t)A(c, 2), dst = (int16_t)A(c, 3), n = (int16_t)A(c, 4);
    if (!p || !ctab || !gr32(ctab)) return;
    int have = qd_ctab_size(ctab);
    for (int k = 0; k < n; ++k) {
        if (src + k < 0 || src + k >= have || !animates(p, dst + k)) continue;
        memcpy(g2h(palette_entry(p, dst + k)), g2h(gr32(ctab) + 8 + 8 * (uint32_t)(src + k) + 2), 6);
    }
}

BRIDGE(b_GetGray)
{
    if (!A(c, 1) || !A(c, 2)) {
        R32(c, 0);
        return;
    }
    uint16_t bg[3], fg[3];
    read_rgb(A(c, 1), bg);
    read_rgb(A(c, 2), fg);
    uint32_t table = device_table(A(c, 0)), first = table ? qd_table_match(table, bg, 4) : 0, last = table ? qd_table_match(table, fg, 4) : 0;
    for (int k = 0; k < 3; ++k) fg[k] = (uint16_t)(((uint32_t)bg[k] + fg[k] + 1) / 2);
    if (table) {
        uint32_t match = qd_table_match(table, fg, 4);
        if (match == first || match == last) {
            R32(c, 0);
            return;
        }
        read_rgb(gr32(table) + 8 + 8 * match + 2, fg);
    }
    write_rgb(A(c, 2), fg);
    R32(c, 1);
}

BRIDGE(b_SetPaletteUpdates)
{
    if (A(c, 0) && gr32(A(c, 0))) gw16(gr32(A(c, 0)) + 2, (uint16_t)A(c, 1));
}

BRIDGE(b_GetPaletteUpdates)
{
    R32(c, A(c, 0) && gr32(A(c, 0)) ? (uint32_t)(int32_t)(int16_t)gr16(gr32(A(c, 0)) + 2) : 0);
}

static const struct bridge_def defs[] = {
    BFN("_GetCTable", b_GetCTable),
    BFN("_DisposeCTable", b_DisposeCTable),
    BFN("_GetCTSeed", b_GetCTSeed),
    BFN("_CTabChanged", b_CTabChanged),
    BFN("_Color2Index", b_Color2Index),
    BFN("_Index2Color", b_Index2Color),
    BFN("_InvertColor", b_InvertColor),
    BFN("_RealColor", b_RealColor),
    BFN("_GetSubTable", b_GetSubTable),
    BFN("_MakeITable", b_MakeITable),
    BFN("_AddSearch", b_AddSearch),
    BFN("_AddComp", b_AddComp),
    BFN("_DelSearch", b_DelSearch),
    BFN("_DelComp", b_DelComp),
    BFN("_SetClientID", b_SetClientID),
    BFN("_ProtectEntry", b_ProtectEntry),
    BFN("_ReserveEntry", b_ReserveEntry),
    BFN("_SetEntries", b_SetEntries),
    BFN("_SaveEntries", b_SaveEntries),
    BFN("_RestoreEntries", b_RestoreEntries),
    BFN("_GetMaxDevice", b_GetMaxDevice),
    BFN("_NewGDevice", b_NewGDevice),
    BFN("_DisposeGDevice", b_DisposeGDevice),
    BFN("_SetDeviceAttribute", b_SetDeviceAttribute),
    BFN("_DeviceLoop", b_DeviceLoop),
    BFN("_ScreenRes", b_ScreenRes),
    BFN("_LMGetScrHRes", b_LMGetScrHRes),
    BFN("_LMGetScrVRes", b_LMGetScrVRes),
    BFN("_LMSetScrHRes", b_LMSetScrHRes),
    BFN("_LMSetScrVRes", b_LMSetScrVRes),
    BFN("_LMGetMainDevice", b_LMGetMainDevice),
    BFN("_LMGetDeviceList", b_LMGetMainDevice),
    BFN("_LMSetMainDevice", b_NoOp),
    BFN("_LMSetDeviceList", b_NoOp),
    BFN("_LMGetTheGDevice", b_LMGetTheGDevice),
    BFN("_LMSetTheGDevice", b_LMSetTheGDevice),
    BFN("_LMGetQDColors", b_LMGetQDColors),
    BFN("_LMSetQDColors", b_LMSetQDColors),
    BFN("_QDGetCGDirectDisplayID", b_QDGetCGDirectDisplayID),
    BFN("_SetDepth", b_SetDepth),
    BFN("_HasDepth", b_HasDepth),
    BFN("_RestoreDeviceClut", b_NoOp),
    BFN("_InitPalettes", b_NoOp),
    BFN("_InitGDevice", b_NoOp),
    BFN("_PortChanged", b_NoOp),
    BFN("_GDeviceChanged", b_NoOp),
    BFN("_OffscreenVersion", b_OffscreenVersion),
    BFN("_PMgrVersion", b_PMgrVersion),
    BFN("_NewDeviceLoopDrawingUPP", b_ReturnFirst),
    BFN("_DisposeDeviceLoopDrawingUPP", b_NoOp),
    BFN("_NewColorSearchUPP", b_ReturnFirst),
    BFN("_DisposeColorSearchUPP", b_NoOp),
    BFN("_NewColorComplementUPP", b_ReturnFirst),
    BFN("_DisposeColorComplementUPP", b_NoOp),
    BFN("_NewPalette", b_NewPalette),
    BFN("_GetNewPalette", b_GetNewPalette),
    BFN("_DisposePalette", b_DisposePalette),
    BFN("_ActivatePalette", b_NoOp),
    BFN("_SetPalette", b_SetPalette),
    BFN("_NSetPalette", b_NSetPalette),
    BFN("_GetPalette", b_GetPalette),
    BFN("_CopyPalette", b_CopyPalette),
    BFN("_ResizePalette", b_ResizePalette),
    BFN("_GetEntryColor", b_GetEntryColor),
    BFN("_SetEntryColor", b_SetEntryColor),
    BFN("_GetEntryUsage", b_GetEntryUsage),
    BFN("_SetEntryUsage", b_SetEntryUsage),
    BFN("_CTab2Palette", b_CTab2Palette),
    BFN("_Palette2CTab", b_Palette2CTab),
    BFN("_PmForeColor", b_PmForeColor),
    BFN("_PmBackColor", b_PmBackColor),
    BFN("_Entry2Index", b_Entry2Index),
    BFN("_SaveFore", b_SaveFore),
    BFN("_SaveBack", b_SaveBack),
    BFN("_RestoreFore", b_RestoreFore),
    BFN("_RestoreBack", b_RestoreBack),
    BFN("_AnimateEntry", b_AnimateEntry),
    BFN("_AnimatePalette", b_AnimatePalette),
    BFN("_GetGray", b_GetGray),
    BFN("_SetPaletteUpdates", b_SetPaletteUpdates),
    BFN("_GetPaletteUpdates", b_GetPaletteUpdates),
};

void qd_color_register(void)
{
    bridge_register(defs, sizeof(defs) / sizeof(defs[0]));
}
