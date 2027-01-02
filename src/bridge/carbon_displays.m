#import "carbon_ui.h"
#include "cgdisplay.h"

#include "../log.h"

#include <pthread.h>

#pragma clang diagnostic ignored "-Wdeprecated-declarations"

uint32_t qt_new_region(void);
void qt_region_set_rect(uint32_t rgn, const int16_t r[4]);

enum {
    dmGenErr = -6220,
    dmNotFoundErr = -6229,
    dmMainDisplayCannotMoveErr = -6231,
    dmNotifyInstalled = 1,
    dmNotifyEvent = 2,
    dmNotifyRemoved = 3,
    dmNotifyPrep = 4,
    dmNotifyDependents = 6,
    dmDepthMode16 = 128,
    dmDepthMode32 = 129,
    dmNoSwitchConfirmBit = 0,
    dmDepthNotAvailableBit = 1,
    dmModeValid = 0,
    dmModeSafe = 1,
    dmModeDefault = 2,
    dmListMagic = 0x646d6c73,
};

enum {
    ENTRY_SIZE = 32,
    SWITCH_SIZE = 16,
    RESOLUTION_SIZE = 32,
    TIMING_SIZE = 20,
    BLOCK_SIZE = 20,
    DEPTH_SIZE = 20,
    VPBLOCK_SIZE = 44,
    NAME_SIZE = 32,
    DISPLAY_INFO_SIZE = 80,
    MODE_RECORD = ENTRY_SIZE + SWITCH_SIZE + RESOLUTION_SIZE + TIMING_SIZE + BLOCK_SIZE + 2 * DEPTH_SIZE +
                  2 * SWITCH_SIZE + 2 * VPBLOCK_SIZE + NAME_SIZE + DISPLAY_INFO_SIZE,
    MAX_MODES = 64,
};

struct dm_list {
    uint32_t guest;
    uint32_t count;
    int modes;
};

struct dm_proc {
    uint32_t proc;
    uint32_t user;
};

struct dm_config {
    uint32_t state;
    int changed;
};

static pthread_mutex_t dm_lock = PTHREAD_RECURSIVE_MUTEX_INITIALIZER;
static struct dm_list lists[64];
static int list_count;
static struct dm_proc extended[32];
static int extended_count;
static uint32_t plain[32];
static int plain_count;
static struct dm_config configs[8];
static int config_count;
static uint32_t desk_region;

static uint32_t display_id(void) { return s32_shown_main_display(); }

static int device_listed(uint32_t device)
{
    for (uint32_t d = carbon_main_device(); d; d = gr32(d) ? gr32(gr32(d) + 30) : 0) {
        if (d == device) return 1;
    }
    return 0;
}

static int mode_sizes(uint32_t sizes[][2])
{
    return s32_display_sizes(sizes, MAX_MODES);
}

static uint32_t mode_of_size(uint32_t width, uint32_t height)
{
    uint32_t sizes[MAX_MODES][2];
    int n = mode_sizes(sizes);
    for (int k = 0; k < n; ++k) {
        if (sizes[k][0] == width && sizes[k][1] == height) return (uint32_t)k + 1;
    }
    return 0;
}

static uint32_t depth_mode(uint32_t bits) { return bits == 16 ? dmDepthMode16 : dmDepthMode32; }

static void update_desk_region(void *context)
{
    (void)context;
    if (!desk_region) return;
    uint32_t device = carbon_main_device();
    int16_t r[4];
    for (int k = 0; k < 4; ++k) r[k] = (int16_t)gr16(gr32(device) + 34 + 2 * (uint32_t)k);
    qt_region_set_rect(desk_region, r);
}

static void dm_send(int16_t message, uint32_t data)
{
    pthread_mutex_lock(&dm_lock);
    struct dm_proc copy[32];
    int count = extended_count;
    memcpy(copy, extended, sizeof(copy));
    pthread_mutex_unlock(&dm_lock);
    for (int k = 0; k < count; ++k) {
        uint32_t args[3] = {copy[k].user, (uint32_t)(int32_t)message, data};
        cpu_call(copy[k].proc, args, 3);
    }
}

static struct dm_config *configuration(uint32_t state)
{
    for (int k = 0; state && k < config_count; ++k) {
        if (configs[k].state == state) return &configs[k];
    }
    return NULL;
}

static void will_change(uint32_t state)
{
    if (!configuration(state)) dm_send(dmNotifyPrep, 0);
}

static void did_change(uint32_t state)
{
    struct dm_config *config = configuration(state);
    if (config) config->changed = 1;
    else dm_send(dmNotifyEvent, 0);
}

static void fill_switch(uint32_t a, uint32_t mode, uint32_t id)
{
    gw16(a, (uint16_t)mode);
    gw32(a + 2, id);
    gw16(a + 6, 0);
    gw32(a + 8, 0);
    gw32(a + 12, 0);
}

static void fill_vpblock(uint32_t a, uint32_t width, uint32_t height, uint32_t bits)
{
    gw32(a, 0);
    gw16(a + 4, (uint16_t)(width * bits / 8));
    gw16(a + 6, 0);
    gw16(a + 8, 0);
    gw16(a + 10, (uint16_t)height);
    gw16(a + 12, (uint16_t)width);
    gw32(a + 22, 72u << 16);
    gw32(a + 26, 72u << 16);
    gw16(a + 30, 16);
    gw16(a + 32, (uint16_t)bits);
    gw16(a + 34, 3);
    gw16(a + 36, bits == 16 ? 5 : 8);
}

static void fill_mode(uint32_t a, uint32_t id, uint32_t width, uint32_t height, int native)
{
    uint32_t entry = a, sw = entry + ENTRY_SIZE, res = sw + SWITCH_SIZE, timing = res + RESOLUTION_SIZE;
    uint32_t block = timing + TIMING_SIZE, depths = block + BLOCK_SIZE, depth_switch = depths + 2 * DEPTH_SIZE;
    uint32_t vp = depth_switch + 2 * SWITCH_SIZE, name = vp + 2 * VPBLOCK_SIZE, info = name + NAME_SIZE;
    gw32(entry + 4, sw);
    gw32(entry + 8, res);
    gw32(entry + 12, timing);
    gw32(entry + 16, block);
    gw32(entry + 20, 1);
    gw32(entry + 24, name);
    gw32(entry + 28, info);
    fill_switch(sw, dmDepthMode32, id);
    gw32(res + 4, id);
    gw32(res + 8, width);
    gw32(res + 12, height);
    gw32(res + 16, 60u << 16);
    gw16(res + 20, dmDepthMode32);
    gw32(timing, id);
    gw32(timing + 8, 'decl');
    gw32(timing + 16, (1u << dmModeValid) | (1u << dmModeSafe) | (native ? 1u << dmModeDefault : 0));
    gw32(block, 2);
    gw32(block + 4, depths);
    for (uint32_t k = 0; k < 2; ++k) {
        uint32_t bits = k ? 32 : 16;
        fill_switch(depth_switch + k * SWITCH_SIZE, depth_mode(bits), id);
        fill_vpblock(vp + k * VPBLOCK_SIZE, width, height, bits);
        gw32(depths + k * DEPTH_SIZE, depth_switch + k * SWITCH_SIZE);
        gw32(depths + k * DEPTH_SIZE + 4, vp + k * VPBLOCK_SIZE);
    }
    char text[NAME_SIZE];
    int length = snprintf(text, sizeof(text), "%u x %u", width, height);
    gw8(name, (uint8_t)length);
    memcpy(g2h(name + 1), text, (size_t)length);
    gw32(info, 1);
}

static uint32_t new_list(int modes, uint32_t *count)
{
    uint32_t sizes[MAX_MODES][2];
    int n = modes ? mode_sizes(sizes) : 0;
    uint32_t native_w = 0, native_h = 0;
    s32_display_desktop(&native_w, &native_h);
    uint32_t guest = gcalloc(1, 16 + (size_t)n * MODE_RECORD);
    if (!guest) return 0;
    gw32(guest, dmListMagic);
    gw32(guest + 4, (uint32_t)n);
    for (int k = 0; k < n; ++k)
        fill_mode(guest + 16 + (uint32_t)k * MODE_RECORD, (uint32_t)k + 1, sizes[k][0], sizes[k][1],
                  sizes[k][0] == native_w && sizes[k][1] == native_h);
    pthread_mutex_lock(&dm_lock);
    if (list_count < 64) lists[list_count++] = (struct dm_list){guest, (uint32_t)n, modes};
    pthread_mutex_unlock(&dm_lock);
    *count = (uint32_t)n;
    return guest;
}

static struct dm_list *find_list(uint32_t guest)
{
    for (int k = 0; guest && k < list_count; ++k) {
        if (lists[k].guest == guest) return &lists[k];
    }
    return NULL;
}

static void make_list(struct gcall *c, int modes, unsigned count_arg)
{
    uint32_t count = 0, list = new_list(modes, &count);
    if (A(c, count_arg)) gw32(A(c, count_arg), count);
    if (A(c, count_arg + 1)) gw32(A(c, count_arg + 1), list);
    R32(c, list ? noErr : (uint32_t)memFullErr);
}

BRIDGE(b_DMGetFirstScreenDevice) { R32(c, carbon_main_device()); }

BRIDGE(b_DMGetNextScreenDevice)
{
    uint32_t device = A(c, 0);
    R32(c, device_listed(device) && gr32(device) ? gr32(gr32(device) + 30) : 0);
}

BRIDGE(b_DMGetDisplayIDByGDevice)
{
    if (device_listed(A(c, 0)) || (A(c, 2) & 0xff)) {
        if (A(c, 1)) gw32(A(c, 1), display_id());
        R32(c, noErr);
        return;
    }
    R32(c, (uint32_t)dmNotFoundErr);
}

BRIDGE(b_DMGetGDeviceByDisplayID)
{
    if (A(c, 0) == display_id() || (A(c, 2) & 0xff)) {
        if (A(c, 1)) gw32(A(c, 1), carbon_main_device());
        R32(c, noErr);
        return;
    }
    R32(c, (uint32_t)dmNotFoundErr);
}

BRIDGE(b_DMNewDisplayModeList)
{
    if (A(c, 0) != display_id()) {
        R32(c, (uint32_t)dmNotFoundErr);
        return;
    }
    make_list(c, 1, 3);
}

BRIDGE(b_DMGetIndexedDisplayModeFromList)
{
    pthread_mutex_lock(&dm_lock);
    struct dm_list *list = find_list(A(c, 0));
    struct dm_list copy = list ? *list : (struct dm_list){0, 0, 0};
    pthread_mutex_unlock(&dm_lock);
    if (!list || !copy.modes) {
        R32(c, (uint32_t)(list ? dmNotFoundErr : paramErr));
        return;
    }
    uint32_t index = A(c, 1);
    if (index >= copy.count) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    if (A(c, 3)) {
        uint32_t args[3] = {A(c, 4), index, copy.guest + 16 + index * MODE_RECORD};
        cpu_call(A(c, 3), args, 3);
    }
    R32(c, noErr);
}

BRIDGE(b_DMGetIndexedComponentFromList) { R32(c, (uint32_t)dmNotFoundErr); }

BRIDGE(b_DMDisposeList)
{
    pthread_mutex_lock(&dm_lock);
    struct dm_list *list = find_list(A(c, 0));
    if (list) {
        gfree(list->guest);
        *list = lists[--list_count];
    }
    pthread_mutex_unlock(&dm_lock);
    R32(c, list ? noErr : (uint32_t)paramErr);
}

BRIDGE(b_DMNewAVPanelList) { make_list(c, 0, 5); }
BRIDGE(b_DMNewAVEngineList) { make_list(c, 0, 5); }
BRIDGE(b_DMNewAVDeviceList) { make_list(c, 0, 3); }
BRIDGE(b_DMNewAVPortListByPortType) { make_list(c, 0, 3); }
BRIDGE(b_DMNewAVPortListByDeviceAVID) { make_list(c, 0, 4); }

BRIDGE(b_DMGetDisplayMode)
{
    if (!device_listed(A(c, 0))) {
        R32(c, (uint32_t)dmNotFoundErr);
        return;
    }
    uint32_t width, height, bits;
    s32_display_mode(&width, &height, &bits);
    if (A(c, 1)) fill_switch(A(c, 1), depth_mode(bits), mode_of_size(width, height));
    R32(c, noErr);
}

BRIDGE(b_DMCheckDisplayMode)
{
    if (!device_listed(A(c, 0))) {
        R32(c, (uint32_t)dmNotFoundErr);
        return;
    }
    uint32_t sizes[MAX_MODES][2], mode = A(c, 1);
    int ok = mode >= 1 && mode <= (uint32_t)mode_sizes(sizes);
    if (ok && A(c, 3)) gw32(A(c, 3), 0);
    if (A(c, 5)) gw8(A(c, 5), (uint8_t)ok);
    R32(c, ok ? noErr : (uint32_t)kCGErrorFailure);
}

BRIDGE(b_DMSetDisplayMode)
{
    uint32_t device = A(c, 0), mode = A(c, 1), depth_ptr = A(c, 2), state = A(c, 4);
    if (!device_listed(device)) {
        R32(c, (uint32_t)dmNotFoundErr);
        return;
    }
    uint32_t width, height, bits, sizes[MAX_MODES][2];
    s32_display_mode(&width, &height, &bits);
    int n = mode_sizes(sizes);
    if (mode > (uint32_t)n) {
        R32(c, (uint32_t)kCGErrorRangeCheck);
        return;
    }
    uint32_t asked = depth_ptr ? gr32(depth_ptr) : 0, new_bits;
    if (asked == 0) new_bits = bits;
    else if (asked <= 16 || asked == dmDepthMode16) new_bits = 16;
    else if (asked <= 32 || asked == dmDepthMode32) new_bits = 32;
    else {
        R32(c, (uint32_t)paramErr);
        return;
    }
    uint32_t new_width = mode ? sizes[mode - 1][0] : width, new_height = mode ? sizes[mode - 1][1] : height;
    int changes = new_width != width || new_height != height || new_bits != bits;
    if (changes) {
        will_change(state);
        s32_display_switch(new_width, new_height, new_bits);
        update_desk_region(NULL);
        did_change(state);
    }
    if (depth_ptr) gw32(depth_ptr, depth_mode(new_bits));
    R32(c, noErr);
}

BRIDGE(b_DMBeginConfigureDisplays)
{
    uint32_t state = s32_handle_new(4, 1);
    if (!state) {
        R32(c, (uint32_t)memFullErr);
        return;
    }
    pthread_mutex_lock(&dm_lock);
    if (config_count < 8) configs[config_count++] = (struct dm_config){state, 0};
    pthread_mutex_unlock(&dm_lock);
    if (A(c, 0)) gw32(A(c, 0), state);
    dm_send(dmNotifyPrep, 0);
    R32(c, noErr);
}

BRIDGE(b_DMEndConfigureDisplays)
{
    pthread_mutex_lock(&dm_lock);
    struct dm_config *config = configuration(A(c, 0));
    int changed = config && config->changed;
    if (config) *config = configs[--config_count];
    pthread_mutex_unlock(&dm_lock);
    if (!config) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    if (changed) dm_send(dmNotifyEvent, 0);
    s32_handle_dispose(A(c, 0));
    R32(c, noErr);
}

static void device_call(struct gcall *c, int32_t result)
{
    R32(c, (uint32_t)(device_listed(A(c, 0)) ? result : dmNotFoundErr));
}

BRIDGE(b_DMSetMainDisplay) { device_call(c, noErr); }
BRIDGE(b_DMEnableDisplay) { device_call(c, kCGErrorIllegalArgument); }
BRIDGE(b_DMDisableDisplay) { device_call(c, kCGErrorIllegalArgument); }
BRIDGE(b_DMMoveDisplay) { device_call(c, dmMainDisplayCannotMoveErr); }
BRIDGE(b_DMGenErr) { R32(c, (uint32_t)dmGenErr); }
BRIDGE(b_DMNoErr) { R32(c, noErr); }
BRIDGE(b_DMNotFound) { R32(c, (uint32_t)dmNotFoundErr); }
BRIDGE(b_DMNothing) { (void)c; }

BRIDGE(b_DMGetDeskRegion)
{
    if (!desk_region) {
        desk_region = qt_new_region();
        s32_display_add_observer(update_desk_region, NULL);
    }
    update_desk_region(NULL);
    if (A(c, 0)) gw32(A(c, 0), desk_region);
    R32(c, noErr);
}

BRIDGE(b_DMStoreFalse)
{
    if (A(c, 0)) gw8(A(c, 0), 0);
    R32(c, noErr);
}

BRIDGE(b_DMStoreTrue)
{
    if (A(c, 0)) gw8(A(c, 0), 1);
    R32(c, noErr);
}

BRIDGE(b_DMMirrorDevices) { R32(c, (uint32_t)kCGErrorRangeCheck); }

BRIDGE(b_DMGetNextMirroredDevice)
{
    if (A(c, 1)) gw32(A(c, 1), 0);
    R32(c, noErr);
}

BRIDGE(b_DMGetDisplayComponent)
{
    if (A(c, 1)) gw32(A(c, 1), 0);
    R32(c, noErr);
}

static void zero_out(uint32_t address, uint32_t size)
{
    if (address) memset(g2h(address), 0, size);
}

BRIDGE(b_DMComponentByAVID)
{
    zero_out(A(c, 1), 4);
    zero_out(A(c, 2), 20);
    zero_out(A(c, 3), 4);
    R32(c, (uint32_t)dmNotFoundErr);
}

BRIDGE(b_DMNewAVIDByComponent)
{
    zero_out(A(c, 3), 4);
    R32(c, (uint32_t)dmNotFoundErr);
}

static int known_avid(struct gcall *c)
{
    if (A(c, 0) == display_id()) return 1;
    R32(c, (uint32_t)kCGErrorIllegalArgument);
    return 0;
}

BRIDGE(b_DMGetNameByAVID)
{
    if (!known_avid(c)) return;
    uint8_t *out = AP(c, 2);
    if (!out) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    __block NSString *name = nil;
    if (!s32_headless()) {
        void (^lookup)(void) = ^{
            NSScreen *screen = [[NSScreen screens] firstObject];
            name = [[screen localizedName] copy];
        };
        s32_main_now(lookup);
    }
    if (![name length]) {
        [name release];
        name = [@"Display" retain];
    }
    uint8_t bytes[256];
    CFIndex used = 0;
    CFStringGetBytes((CFStringRef)name, CFRangeMake(0, (CFIndex)[name length]), kCFStringEncodingMacRoman, '?', false, bytes,
                     255, &used);
    out[0] = (uint8_t)used;
    memcpy(out + 1, bytes, (size_t)used);
    [name release];
    R32(c, noErr);
}

BRIDGE(b_DMGetEnableByAVID)
{
    if (!known_avid(c)) return;
    if (A(c, 1)) gw8(A(c, 1), 1);
    if (A(c, 2)) gw8(A(c, 2), 0);
    R32(c, noErr);
}

BRIDGE(b_DMSetEnableByAVID)
{
    if (!known_avid(c)) return;
    R32(c, noErr);
}

BRIDGE(b_DMGetAVPowerState)
{
    if (!known_avid(c)) return;
    if (A(c, 1)) {
        zero_out(A(c, 1), 16);
        gw32(A(c, 1), 3);
    }
    R32(c, noErr);
}

BRIDGE(b_DMSetAVPowerState)
{
    if (!known_avid(c)) return;
    R32(c, noErr);
}

BRIDGE(b_DMGetGraphicInfoByAVID)
{
    if (!known_avid(c)) return;
    zero_out(A(c, 1), 4);
    zero_out(A(c, 2), 4);
    zero_out(A(c, 3), 4);
    R32(c, noErr);
}

BRIDGE(b_DMGetDeviceAVIDByPortAVID)
{
    if (!known_avid(c)) return;
    if (A(c, 1)) gw32(A(c, 1), A(c, 0));
    R32(c, noErr);
}

BRIDGE(b_DMRegisterExtendedNotifyProc)
{
    uint32_t proc = A(c, 0), user = A(c, 1);
    if (!proc) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    pthread_mutex_lock(&dm_lock);
    int found = 0, full = extended_count == 32;
    for (int k = 0; k < extended_count; ++k) found |= extended[k].proc == proc && extended[k].user == user;
    if (!found && !full) extended[extended_count++] = (struct dm_proc){proc, user};
    pthread_mutex_unlock(&dm_lock);
    if (full && !found) {
        R32(c, (uint32_t)memFullErr);
        return;
    }
    uint32_t args[3] = {user, dmNotifyInstalled, 0};
    cpu_call(proc, args, 3);
    R32(c, noErr);
}

BRIDGE(b_DMRemoveExtendedNotifyProc)
{
    uint32_t proc = A(c, 0), user = A(c, 1);
    pthread_mutex_lock(&dm_lock);
    int index = -1;
    for (int k = 0; k < extended_count && index < 0; ++k) {
        if (extended[k].proc == proc && extended[k].user == user) index = k;
    }
    pthread_mutex_unlock(&dm_lock);
    if (index < 0) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    uint32_t args[3] = {user, dmNotifyRemoved, 0};
    cpu_call(proc, args, 3);
    pthread_mutex_lock(&dm_lock);
    for (int k = 0; k < extended_count; ++k) {
        if (extended[k].proc == proc && extended[k].user == user) {
            memmove(&extended[k], &extended[k + 1], sizeof(extended[0]) * (size_t)(extended_count - k - 1));
            --extended_count;
            break;
        }
    }
    pthread_mutex_unlock(&dm_lock);
    R32(c, noErr);
}

BRIDGE(b_DMRegisterNotifyProc)
{
    pthread_mutex_lock(&dm_lock);
    int found = 0;
    for (int k = 0; k < plain_count; ++k) found |= plain[k] == A(c, 0);
    if (!found && plain_count < 32) plain[plain_count++] = A(c, 0);
    pthread_mutex_unlock(&dm_lock);
    R32(c, noErr);
}

BRIDGE(b_DMRemoveNotifyProc)
{
    pthread_mutex_lock(&dm_lock);
    int found = 0;
    for (int k = 0; k < plain_count && !found; ++k) {
        if (plain[k] == A(c, 0)) {
            memmove(&plain[k], &plain[k + 1], sizeof(plain[0]) * (size_t)(plain_count - k - 1));
            --plain_count;
            found = 1;
        }
    }
    pthread_mutex_unlock(&dm_lock);
    R32(c, found ? noErr : (uint32_t)paramErr);
}

BRIDGE(b_DMSendDependentNotification)
{
    uint32_t record = gcalloc(1, 32);
    if (record) {
        gw32(record, A(c, 0));
        gw32(record + 4, A(c, 1));
        gw32(record + 8, A(c, 2));
        gw32(record + 12, A(c, 3));
        dm_send(dmNotifyDependents, record);
        gfree(record);
    }
    R32(c, noErr);
}

static const struct bridge_def defs[] = {
    BFN("_DMGetFirstScreenDevice", b_DMGetFirstScreenDevice),
    BFN("_DMGetNextScreenDevice", b_DMGetNextScreenDevice),
    BFN("_DMGetDisplayIDByGDevice", b_DMGetDisplayIDByGDevice),
    BFN("_DMGetGDeviceByDisplayID", b_DMGetGDeviceByDisplayID),
    BFN("_DMNewDisplayModeList", b_DMNewDisplayModeList),
    BFN("_DMGetIndexedDisplayModeFromList", b_DMGetIndexedDisplayModeFromList),
    BFN("_DMGetIndexedComponentFromList", b_DMGetIndexedComponentFromList),
    BFN("_DMDisposeList", b_DMDisposeList),
    BFN("_DMNewAVPanelList", b_DMNewAVPanelList),
    BFN("_DMNewAVEngineList", b_DMNewAVEngineList),
    BFN("_DMNewAVDeviceList", b_DMNewAVDeviceList),
    BFN("_DMNewAVPortListByPortType", b_DMNewAVPortListByPortType),
    BFN("_DMNewAVPortListByDeviceAVID", b_DMNewAVPortListByDeviceAVID),
    BFN("_DMGetDisplayMode", b_DMGetDisplayMode),
    BFN("_DMCheckDisplayMode", b_DMCheckDisplayMode),
    BFN("_DMSetDisplayMode", b_DMSetDisplayMode),
    BFN("_DMBeginConfigureDisplays", b_DMBeginConfigureDisplays),
    BFN("_DMEndConfigureDisplays", b_DMEndConfigureDisplays),
    BFN("_DMSetMainDisplay", b_DMSetMainDisplay),
    BFN("_DMEnableDisplay", b_DMEnableDisplay),
    BFN("_DMDisableDisplay", b_DMDisableDisplay),
    BFN("_DMMoveDisplay", b_DMMoveDisplay),
    BFN("_DMRemoveDisplay", b_DMGenErr),
    BFN("_DMNewDisplay", b_DMGenErr),
    BFN("_DMAddDisplay", b_DMGenErr),
    BFN("_DMDisposeDisplay", b_DMGenErr),
    BFN("_DMConfirmConfiguration", b_DMNoErr),
    BFN("_DMSaveScreenPrefs", b_DMNoErr),
    BFN("_DMResolveDisplayComponents", b_DMNoErr),
    BFN("_DMBlockMirroring", b_DMNoErr),
    BFN("_DMUnblockMirroring", b_DMNoErr),
    BFN("_DMGetDeskRegion", b_DMGetDeskRegion),
    BFN("_DMDrawDesktopRect", b_DMNothing),
    BFN("_DMDrawDesktopRegion", b_DMNothing),
    BFN("_DMIsMirroringOn", b_DMStoreFalse),
    BFN("_DMCanMirrorNow", b_DMStoreFalse),
    BFN("_DMQDIsMirroringCapable", b_DMStoreTrue),
    BFN("_DMMirrorDevices", b_DMMirrorDevices),
    BFN("_DMUnmirrorDevice", b_DMNoErr),
    BFN("_DMGetNextMirroredDevice", b_DMGetNextMirroredDevice),
    BFN("_DMGetDisplayComponent", b_DMGetDisplayComponent),
    BFN("_DMSetDisplayComponent", b_DMNotFound),
    BFN("_DMDisposeAVComponent", b_DMNotFound),
    BFN("_DMGetDeviceComponentByAVID", b_DMComponentByAVID),
    BFN("_DMGetPortComponentByAVID", b_DMComponentByAVID),
    BFN("_DMNewAVIDByDeviceComponent", b_DMNewAVIDByComponent),
    BFN("_DMNewAVIDByPortComponent", b_DMNewAVIDByComponent),
    BFN("_DMGetNameByAVID", b_DMGetNameByAVID),
    BFN("_DMGetEnableByAVID", b_DMGetEnableByAVID),
    BFN("_DMSetEnableByAVID", b_DMSetEnableByAVID),
    BFN("_DMGetAVPowerState", b_DMGetAVPowerState),
    BFN("_DMSetAVPowerState", b_DMSetAVPowerState),
    BFN("_DMGetGraphicInfoByAVID", b_DMGetGraphicInfoByAVID),
    BFN("_DMGetDeviceAVIDByPortAVID", b_DMGetDeviceAVIDByPortAVID),
    BFN("_DMRegisterExtendedNotifyProc", b_DMRegisterExtendedNotifyProc),
    BFN("_DMRemoveExtendedNotifyProc", b_DMRemoveExtendedNotifyProc),
    BFN("_DMRegisterNotifyProc", b_DMRegisterNotifyProc),
    BFN("_DMRemoveNotifyProc", b_DMRemoveNotifyProc),
    BFN("_DMSendDependentNotification", b_DMSendDependentNotification),
    BFN("_NewDMNotificationUPP", bridge_upp_new),
    BFN("_NewDMExtendedNotificationUPP", bridge_upp_new),
    BFN("_NewDMComponentListIteratorUPP", bridge_upp_new),
    BFN("_NewDMDisplayModeListIteratorUPP", bridge_upp_new),
    BFN("_NewDMProfileListIteratorUPP", bridge_upp_new),
    BFN("_NewDMDisplayListIteratorUPP", bridge_upp_new),
    BFN("_DisposeDMNotificationUPP", bridge_upp_dispose),
    BFN("_DisposeDMExtendedNotificationUPP", bridge_upp_dispose),
    BFN("_DisposeDMComponentListIteratorUPP", bridge_upp_dispose),
    BFN("_DisposeDMDisplayModeListIteratorUPP", bridge_upp_dispose),
    BFN("_DisposeDMProfileListIteratorUPP", bridge_upp_dispose),
    BFN("_DisposeDMDisplayListIteratorUPP", bridge_upp_dispose),
    BFN("_InvokeDMNotificationUPP", bridge_upp_invoke1),
    BFN("_InvokeDMExtendedNotificationUPP", bridge_upp_invoke3),
    BFN("_InvokeDMComponentListIteratorUPP", bridge_upp_invoke3),
    BFN("_InvokeDMDisplayModeListIteratorUPP", bridge_upp_invoke3),
    BFN("_InvokeDMProfileListIteratorUPP", bridge_upp_invoke3),
    BFN("_InvokeDMDisplayListIteratorUPP", bridge_upp_invoke3),
};

void bridge_carbon_displays_register(void)
{
    bridge_register(defs, sizeof(defs) / sizeof(defs[0]));
}
