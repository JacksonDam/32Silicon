#include "bridge.h"
#include "handles.h"
#include "iokit.h"
#include "../log.h"

#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/IOKitLib.h>
#include <IOKit/hidsystem/IOHIDLib.h>
#include <IOKit/hidsystem/IOHIDParameter.h>
#include <IOKit/hidsystem/event_status_driver.h>
#include <mach/mach.h>
#include <pthread.h>
#include <string.h>

#pragma clang diagnostic ignored "-Wdeprecated-declarations"

/* The event system's settings belong to every program on the Mac, so what a guest sets is kept for the guest alone:
 * it reads its own value back and the user's mouse and keyboard stay as they are. */

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static CFMutableDictionaryRef settings;

static CFStringRef key_from(uint32_t guest)
{
    CFTypeRef key = guest ? s32_cf_from_guest(guest) : NULL;
    return key && CFGetTypeID(key) == CFStringGetTypeID() ? key : NULL;
}

static int live(uint32_t handle)
{
    mach_port_type_t type = 0;
    return handle && mach_port_type(mach_task_self(), handle, &type) == KERN_SUCCESS && (type & MACH_PORT_TYPE_SEND);
}

static CFTypeRef copy_setting(CFStringRef key)
{
    pthread_mutex_lock(&lock);
    CFTypeRef value = settings ? CFDictionaryGetValue(settings, key) : NULL;
    if (value) CFRetain(value);
    pthread_mutex_unlock(&lock);
    return value;
}

static void keep_setting(CFStringRef key, CFTypeRef value)
{
    pthread_mutex_lock(&lock);
    if (!settings)
        settings = CFDictionaryCreateMutable(NULL, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    CFDictionarySetValue(settings, key, value);
    pthread_mutex_unlock(&lock);
}

static kern_return_t copy_value(uint32_t handle, CFStringRef key, CFTypeRef *value)
{
    *value = NULL;
    if (!live(handle)) return MACH_SEND_INVALID_DEST;
    if (!key) return kIOReturnBadArgument;
    *value = copy_setting(key);
    if (*value) return KERN_SUCCESS;
    if (IOHIDCopyCFTypeParameter(handle, key, value) == KERN_SUCCESS && *value) return KERN_SUCCESS;
    // The host has no mouse setting until something sets one; 10.x always had this default.
    if (!CFEqual(key, CFSTR(kIOHIDMouseAccelerationType))) return kIOReturnBadArgument;
    int32_t fixed = 0xb000;
    *value = CFNumberCreate(NULL, kCFNumberSInt32Type, &fixed);
    return KERN_SUCCESS;
}

static kern_return_t get_acceleration(uint32_t handle, CFStringRef key, uint32_t out)
{
    CFTypeRef value;
    kern_return_t r = copy_value(handle, key, &value);
    if (r != KERN_SUCCESS) return r;
    int64_t fixed = 0;
    if (CFGetTypeID(value) == CFNumberGetTypeID()) CFNumberGetValue(value, kCFNumberSInt64Type, &fixed);
    else r = kIOReturnBadArgument;
    CFRelease(value);
    if (r == KERN_SUCCESS && out) {
        double acceleration = (double)(int32_t)fixed / 65536;
        memcpy(g2h(out), &acceleration, sizeof(acceleration));
    }
    return r;
}

static kern_return_t set_acceleration(uint32_t handle, CFStringRef key, double acceleration)
{
    if (!live(handle)) return MACH_SEND_INVALID_DEST;
    if (!key) return kIOReturnBadArgument;
    int32_t fixed = (int32_t)(acceleration * 65536);
    CFNumberRef value = CFNumberCreate(NULL, kCFNumberSInt32Type, &fixed);
    keep_setting(key, value);
    CFRelease(value);
    return KERN_SUCCESS;
}

BRIDGE(b_IOHIDGetAccelerationWithKey) { R32(c, (uint32_t)get_acceleration(A(c, 0), key_from(A(c, 1)), A(c, 2))); }
BRIDGE(b_IOHIDSetAccelerationWithKey) { R32(c, (uint32_t)set_acceleration(A(c, 0), key_from(A(c, 1)), AD(c, 2))); }
BRIDGE(b_IOHIDGetMouseAcceleration) { R32(c, (uint32_t)get_acceleration(A(c, 0), CFSTR(kIOHIDMouseAccelerationType), A(c, 1))); }
BRIDGE(b_IOHIDSetMouseAcceleration) { R32(c, (uint32_t)set_acceleration(A(c, 0), CFSTR(kIOHIDMouseAccelerationType), AD(c, 1))); }
BRIDGE(b_IOHIDGetScrollAcceleration) { R32(c, (uint32_t)get_acceleration(A(c, 0), CFSTR(kIOHIDScrollAccelerationKey), A(c, 1))); }
BRIDGE(b_IOHIDSetScrollAcceleration) { R32(c, (uint32_t)set_acceleration(A(c, 0), CFSTR(kIOHIDScrollAccelerationKey), AD(c, 1))); }

/* A number travels as 4 bytes unless it needs 8, whatever the size asked for. */
BRIDGE(b_IOHIDGetParameter)
{
    CFTypeRef value;
    kern_return_t r = copy_value(A(c, 0), key_from(A(c, 1)), &value);
    if (r != KERN_SUCCESS) {
        R32(c, (uint32_t)r);
        return;
    }
    int64_t number = 0;
    const void *bytes = &number;
    uint32_t size = 0;
    if (CFGetTypeID(value) == CFNumberGetTypeID()) {
        CFNumberGetValue(value, kCFNumberSInt64Type, &number);
        size = number == (int32_t)number || number == (uint32_t)number ? 4 : 8;
    } else if (CFGetTypeID(value) == CFDataGetTypeID()) {
        bytes = CFDataGetBytePtr(value);
        size = (uint32_t)CFDataGetLength(value);
    } else {
        r = kIOReturnBadArgument;
    }
    if (r == KERN_SUCCESS) {
        uint32_t room = A(c, 2);
        if (A(c, 3)) memcpy(AP(c, 3), bytes, size < room ? size : room);
        if (A(c, 4)) gw32(A(c, 4), size);
    }
    CFRelease(value);
    R32(c, (uint32_t)r);
}

BRIDGE(b_IOHIDSetParameter)
{
    CFStringRef key = key_from(A(c, 1));
    uint32_t size = A(c, 3);
    if (!live(A(c, 0))) {
        R32(c, MACH_SEND_INVALID_DEST);
        return;
    }
    if (!key || !A(c, 2)) {
        R32(c, (uint32_t)kIOReturnBadArgument);
        return;
    }
    CFTypeRef value = size == 4   ? (CFTypeRef)CFNumberCreate(NULL, kCFNumberSInt32Type, AP(c, 2))
                      : size == 8 ? (CFTypeRef)CFNumberCreate(NULL, kCFNumberSInt64Type, AP(c, 2))
                                  : (CFTypeRef)CFDataCreate(NULL, AP(c, 2), size);
    keep_setting(key, value);
    CFRelease(value);
    R32(c, KERN_SUCCESS);
}

BRIDGE(b_IOHIDCopyCFTypeParameter)
{
    CFTypeRef value;
    kern_return_t r = copy_value(A(c, 0), key_from(A(c, 1)), &value);
    if (A(c, 2)) gw32(A(c, 2), value ? s32_cf_to_guest(value) : 0);
    R32(c, (uint32_t)r);
}

BRIDGE(b_IOHIDSetCFTypeParameter)
{
    CFStringRef key = key_from(A(c, 1));
    CFTypeRef value = A(c, 2) ? s32_cf_from_guest(A(c, 2)) : NULL;
    kern_return_t r = !live(A(c, 0)) ? MACH_SEND_INVALID_DEST : !key || !value ? kIOReturnBadArgument : KERN_SUCCESS;
    if (r == KERN_SUCCESS) keep_setting(key, value);
    R32(c, (uint32_t)r);
}

static int button_mode = -1;

BRIDGE(b_IOHIDGetMouseButtonMode)
{
    int mode = button_mode;
    kern_return_t r = !live(A(c, 0)) ? MACH_SEND_INVALID_DEST : mode < 0 ? IOHIDGetMouseButtonMode(A(c, 0), &mode) : KERN_SUCCESS;
    if (r == KERN_SUCCESS && A(c, 1)) gw32(A(c, 1), (uint32_t)mode);
    R32(c, (uint32_t)r);
}

BRIDGE(b_IOHIDSetMouseButtonMode)
{
    kern_return_t r = live(A(c, 0)) ? KERN_SUCCESS : MACH_SEND_INVALID_DEST;
    if (r == KERN_SUCCESS) button_mode = (int)A(c, 1);
    R32(c, (uint32_t)r);
}

static int lock_states[3] = {-1, -1, -1};

BRIDGE(b_IOHIDGetModifierLockState)
{
    uint32_t selector = A(c, 1);
    bool state = false;
    kern_return_t r = !live(A(c, 0)) ? MACH_SEND_INVALID_DEST : selector < 1 || selector > 2 ? kIOReturnBadArgument : KERN_SUCCESS;
    if (r == KERN_SUCCESS) {
        if (lock_states[selector] >= 0) state = lock_states[selector];
        else r = IOHIDGetModifierLockState(A(c, 0), (int)selector, &state);
    }
    if (r == KERN_SUCCESS && A(c, 2)) *(uint8_t *)AP(c, 2) = state;
    R32(c, (uint32_t)r);
}

BRIDGE(b_IOHIDSetModifierLockState)
{
    uint32_t selector = A(c, 1);
    kern_return_t r = !live(A(c, 0)) ? MACH_SEND_INVALID_DEST : selector < 1 || selector > 2 ? kIOReturnBadArgument : KERN_SUCCESS;
    if (r == KERN_SUCCESS) lock_states[selector] = (A(c, 2) & 0xff) != 0;
    R32(c, (uint32_t)r);
}

BRIDGE(b_NXOpenEventStatus) { R32(c, NXOpenEventStatus()); }

BRIDGE(b_NXCloseEventStatus)
{
    if (live(A(c, 0))) NXCloseEventStatus(A(c, 0));
}

static double key_interval, key_threshold, click_time;
static float click_space[2];

static double kept_or(uint32_t handle, double kept, double (*read)(NXEventHandle))
{
    if (!live(handle)) return 0;
    return kept > 0 ? kept : read(handle);
}

BRIDGE(b_NXKeyRepeatInterval) { RD(c, kept_or(A(c, 0), key_interval, NXKeyRepeatInterval)); }
BRIDGE(b_NXKeyRepeatThreshold) { RD(c, kept_or(A(c, 0), key_threshold, NXKeyRepeatThreshold)); }
BRIDGE(b_NXClickTime) { RD(c, kept_or(A(c, 0), click_time, NXClickTime)); }
BRIDGE(b_NXSetKeyRepeatInterval) { key_interval = AD(c, 1); }
BRIDGE(b_NXSetKeyRepeatThreshold) { key_threshold = AD(c, 1); }
BRIDGE(b_NXSetClickTime) { click_time = AD(c, 1); }
BRIDGE(b_NXResetKeyboard) { key_interval = key_threshold = 0; }

BRIDGE(b_NXResetMouse) { click_time = click_space[0] = click_space[1] = 0; }

BRIDGE(b_NXSetClickSpace)
{
    if (A(c, 1)) memcpy(click_space, AP(c, 1), sizeof(click_space));
}

BRIDGE(b_NXGetClickSpace)
{
    static const float usual[2] = {3, 3};
    if (A(c, 1) && live(A(c, 0))) memcpy(AP(c, 1), click_space[0] > 0 ? click_space : usual, sizeof(usual));
}

/* Steps of speed for the mouse: a program saves them, sets one step so that nothing is sped up, and puts them back. */
enum { MOST_STEPS = 20 };
static struct {
    int32_t count;
    int16_t thresholds[MOST_STEPS], factors[MOST_STEPS];
} mouse_steps = {1, {1}, {1}};

BRIDGE(b_NXSetMouseScaling)
{
    if (!A(c, 1) || !live(A(c, 0))) return;
    memcpy(&mouse_steps, AP(c, 1), sizeof(mouse_steps));
    if (mouse_steps.count < 0) mouse_steps.count = 0;
    if (mouse_steps.count > MOST_STEPS) mouse_steps.count = MOST_STEPS;
}

BRIDGE(b_NXGetMouseScaling)
{
    if (A(c, 1) && live(A(c, 0))) memcpy(AP(c, 1), &mouse_steps, sizeof(mouse_steps));
}

/* The host lists no devices any more: one keyboard and one mouse are always there. */
BRIDGE(b_NXEventSystemInfo)
{
    enum { DEVICE = 4, ADB = NX_EVS_DEVICE_INTERFACE_ADB };
    uint32_t info = A(c, 2), room = info && A(c, 3) ? gr32(A(c, 3)) : 0;
    if (!room || !live(A(c, 0))) {
        R32(c, 0);
        return;
    }
    const uint32_t devices[2][DEVICE] = {{ADB, 0, NX_EVS_DEVICE_TYPE_KEYBOARD, (uint32_t)cpu_call(bridge_lookup("_LMGetKbdType"), NULL, 0) & 0xff},
                                         {NX_EVS_DEVICE_INTERFACE_OTHER, 0, NX_EVS_DEVICE_TYPE_MOUSE, 0}};
    uint32_t count = room < DEVICE ? 0 : room < 2 * DEVICE ? DEVICE : 2 * DEVICE;
    memcpy(g2h(info), devices, count * 4);
    gw32(A(c, 3), count);
    R32(c, info);
}

/* these belong to the window server's own connection */
BRIDGE(b_window_server_only) { R32(c, live(A(c, 0)) ? (uint32_t)kIOReturnUnsupported : MACH_SEND_INVALID_DEST); }

BRIDGE(b_IOHIDGetButtonEventNum)
{
    int number = 0;
    kern_return_t r = live(A(c, 0)) ? IOHIDGetButtonEventNum(A(c, 0), (NXMouseButton)A(c, 1), &number) : MACH_SEND_INVALID_DEST;
    if (r == KERN_SUCCESS && A(c, 2)) gw32(A(c, 2), (uint32_t)number);
    R32(c, (uint32_t)r);
}

/* Posting makes the host ask the user for permission to control the Mac. */
BRIDGE(b_not_permitted)
{
    static int warned;
    if (!warned++) s32_warn("iokit: %s is refused", bridge_current_name(c));
    R32(c, (uint32_t)kIOReturnNotPermitted);
}

static const struct bridge_def defs[] = {
    BFN("_IOHIDGetAccelerationWithKey", b_IOHIDGetAccelerationWithKey),
    BFN("_IOHIDSetAccelerationWithKey", b_IOHIDSetAccelerationWithKey),
    BFN("_IOHIDGetMouseAcceleration", b_IOHIDGetMouseAcceleration),
    BFN("_IOHIDSetMouseAcceleration", b_IOHIDSetMouseAcceleration),
    BFN("_IOHIDGetScrollAcceleration", b_IOHIDGetScrollAcceleration),
    BFN("_IOHIDSetScrollAcceleration", b_IOHIDSetScrollAcceleration),
    BFN("_IOHIDGetParameter", b_IOHIDGetParameter),
    BFN("_IOHIDSetParameter", b_IOHIDSetParameter),
    BFN("_IOHIDCopyCFTypeParameter", b_IOHIDCopyCFTypeParameter),
    BFN("_IOHIDSetCFTypeParameter", b_IOHIDSetCFTypeParameter),
    BFN("_IOHIDGetMouseButtonMode", b_IOHIDGetMouseButtonMode),
    BFN("_IOHIDSetMouseButtonMode", b_IOHIDSetMouseButtonMode),
    BFN("_IOHIDGetModifierLockState", b_IOHIDGetModifierLockState),
    BFN("_IOHIDSetModifierLockState", b_IOHIDSetModifierLockState),
    BFN("_IOHIDPostEvent", b_not_permitted),
    BFN("_NXOpenEventStatus", b_NXOpenEventStatus),
    BFN("_NXCloseEventStatus", b_NXCloseEventStatus),
    BFN("_NXKeyRepeatInterval", b_NXKeyRepeatInterval),
    BFN("_NXKeyRepeatThreshold", b_NXKeyRepeatThreshold),
    BFN("_NXClickTime", b_NXClickTime),
    BFN("_NXSetKeyRepeatInterval", b_NXSetKeyRepeatInterval),
    BFN("_NXSetKeyRepeatThreshold", b_NXSetKeyRepeatThreshold),
    BFN("_NXSetClickTime", b_NXSetClickTime),
    BFN("_NXResetKeyboard", b_NXResetKeyboard),
    BFN("_NXResetMouse", b_NXResetMouse),
    BFN("_NXSetClickSpace", b_NXSetClickSpace),
    BFN("_NXSetMouseScaling", b_NXSetMouseScaling),
    BFN("_NXGetMouseScaling", b_NXGetMouseScaling),
    BFN("_NXGetClickSpace", b_NXGetClickSpace),
    BFN("_NXEventSystemInfo", b_NXEventSystemInfo),
    BFN("_IOHIDGetButtonEventNum", b_IOHIDGetButtonEventNum),
    BFN("_IOHIDCreateSharedMemory", b_window_server_only),
    BFN("_IOHIDSetEventsEnable", b_window_server_only),
    BFN("_IOHIDSetCursorEnable", b_window_server_only),
    BFN("_IOHIDSetCursorBounds", b_window_server_only),
    BFN("_IOHIDSetMouseLocation", b_window_server_only),
};

void bridge_iohidsystem_register(void)
{
    bridge_register(defs, sizeof(defs) / sizeof(defs[0]));
}
