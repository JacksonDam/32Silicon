#import <AppKit/AppKit.h>
#include <ApplicationServices/ApplicationServices.h>
#include <IOKit/graphics/IOGraphicsTypes.h>

#include <objc/runtime.h>
#include "bridge.h"
#include "iokit.h"
#include "cf.h"
#include "cgdisplay.h"
#include "saved_settings.h"
#include "screen_memory.h"
#include "cocoa_display.h"
#include "glcontext.h"
#include "handles.h"
#include "window.h"
#include "../host.h"
#include "../log.h"

#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <time.h>

#pragma clang diagnostic ignored "-Wdeprecated-declarations"

struct mode {
    uint32_t width;
    uint32_t height;
    uint32_t depth;
};

static pthread_mutex_t lock = PTHREAD_RECURSIVE_MUTEX_INITIALIZER;
static struct mode native_mode;
static uint32_t native_pixels[2], screen_pixels[2], whole_pixels[2];
static double camera_strip;
static struct mode current_mode;
static int switched;

/* Retina Mode: the program is told the panel's pixels as the size of its desktop, whatever size in points macOS gives it. Its windows
   stay where they are in points: the real desktop is the top left part of the larger one. What covers the larger one is shown
   like a mode of that size, pixel for pixel. */
static int retina; /* also: the panel has more pixels than the desktop has points */
static struct mode desktop_mode;
static int desktop_lift, covering;
static double picture_aspect;
static int captured;
static int cursor_hidden;
static struct { uint32_t callback, user; } reconfiguration[32];
static int reconfiguration_count;

struct observer {
    void (*changed)(void *context);
    void *context;
};

static struct observer observers[16];
static int observer_count;

/* How much of a screen's top is beside its camera. No display of the time had that: AppKit's full screen leaves it out while
   the screen's size counts it, and what a game draws there is hidden. So the program's display begins below it. */
static double screen_strip(NSScreen *screen)
{
    static int pretend = -2; /* -1: as the screen says; 0: the whole screen, also behind the camera */
    if (pretend < -1) {
        const char *strip = getenv("S32_CAMERA_STRIP");
        pretend = strip ? MAX(atoi(strip), 0) : s32_saved_setting("UseCameraStrip", 0) ? 0 : -1;
    }
    if (pretend >= 0) return [screen isEqual:[[NSScreen screens] firstObject]] ? pretend : 0;
    if (@available(macOS 12.0, *)) return s32_headless() ? 0 : [screen safeAreaInsets].top;
    return 0;
}

NSRect s32_screen_area(NSScreen *screen)
{
    NSRect area = [screen frame];
    area.size.height -= screen_strip(screen);
    return area;
}

/* A scaled desktop can have more pixels than the screen: a 4K monitor that looks like 2560 x 1440 is drawn at 5120 x 2880.
   macOS marks the modes of the screen's true size as native. */
static void read_screen_pixels(uint32_t size[2])
{
    const void *key = kCGDisplayShowDuplicateLowResolutionModes, *yes = kCFBooleanTrue;
    CFDictionaryRef options = CFDictionaryCreate(NULL, &key, &yes, 1, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    CFArrayRef modes = CGDisplayCopyAllDisplayModes(CGMainDisplayID(), options);
    CFRelease(options);
    for (CFIndex k = 0; modes && k < CFArrayGetCount(modes); ++k) {
        CGDisplayModeRef mode = (CGDisplayModeRef)CFArrayGetValueAtIndex(modes, k);
        if (!(CGDisplayModeGetIOFlags(mode) & kDisplayModeNativeFlag) || CGDisplayModeGetPixelWidth(mode) <= size[0]) continue;
        size[0] = (uint32_t)CGDisplayModeGetPixelWidth(mode);
        size[1] = (uint32_t)CGDisplayModeGetPixelHeight(mode);
    }
    if (modes) CFRelease(modes);
}

static int wants_retina(void)
{
    static int wants = -1;
    if (wants < 0) {
        const char *mode = getenv("S32_RETINA");
        wants = mode && *mode ? atoi(mode) != 0 : s32_saved_setting("RetinaMode", 0) != 0;
    }
    return wants;
}

/* The panel's part that the desktop is shown on: a mode of another shape leaves some of it black. */
static void fit_panel(uint32_t panel[2])
{
    double scale = fmin((double)panel[0] / native_pixels[0], (double)panel[1] / native_pixels[1]);
    for (int k = 0; k < 2; ++k) {
        uint32_t size = (uint32_t)lround(native_pixels[k] * scale);
        if (size + 2 < panel[k]) panel[k] = size;
    }
}

static int is_desktop(const struct mode *mode) { return mode->width == desktop_mode.width && mode->height == desktop_mode.height; }

/* With the lock. */
static void note_mapping(void)
{
    int larger = retina && is_desktop(&current_mode);
    switched = (current_mode.width != native_mode.width || current_mode.height != native_mode.height) &&
               (!larger || captured || covering || s32_cgl_fullscreen_contexts());
    __atomic_store_n(&desktop_lift, larger && !switched ? (int)(desktop_mode.height - native_mode.height) : 0, __ATOMIC_RELEASE);
}

static void note_displays(void)
{
    if (s32_headless() || !s32_log_in_file()) return;
    CGDirectDisplayID ids[8];
    uint32_t n = 0;
    CGGetActiveDisplayList(8, ids, &n);
    for (uint32_t k = 0; k < n; ++k) {
        CGRect b = CGDisplayBounds(ids[k]);
        CGDisplayModeRef mode = CGDisplayCopyDisplayMode(ids[k]);
        s32_note("display %u of %u: %.0fx%.0f at %.0f,%.0f, %zux%zu pixels, %.0f Hz%s%s", k + 1, n, b.size.width, b.size.height, b.origin.x, b.origin.y,
                 mode ? CGDisplayModeGetPixelWidth(mode) : 0, mode ? CGDisplayModeGetPixelHeight(mode) : 0, mode ? CGDisplayModeGetRefreshRate(mode) : 0,
                 ids[k] == CGMainDisplayID() ? ", main" : "", CGDisplayIsBuiltin(ids[k]) ? ", built in" : "");
        if (mode) CGDisplayModeRelease(mode);
    }
}

static void ensure_native(void)
{
    if (native_mode.width) return;
    CGRect bounds = CGDisplayBounds(CGMainDisplayID());
    native_mode.width = bounds.size.width > 0 ? (uint32_t)bounds.size.width : 1440;
    native_mode.height = bounds.size.height > 0 ? (uint32_t)bounds.size.height : 900;
    native_pixels[0] = native_pixels[1] = 0;
    CGDisplayModeRef mode = CGDisplayCopyDisplayMode(CGMainDisplayID());
    if (mode) {
        native_pixels[0] = (uint32_t)CGDisplayModeGetPixelWidth(mode);
        native_pixels[1] = (uint32_t)CGDisplayModeGetPixelHeight(mode);
        CGDisplayModeRelease(mode);
    }
    uint32_t screen[2] = {0, 0};
    const char *pretend = s32_headless() ? getenv("S32_HEADLESS_SCREEN") : NULL;
    unsigned width, height, scale = 1;
    if (pretend && sscanf(pretend, "%ux%u@%u/%ux%u", &width, &height, &scale, &screen[0], &screen[1]) >= 2 && width && height) {
        native_mode.width = width;
        native_mode.height = height;
        native_pixels[0] = width * scale;
        native_pixels[1] = height * scale;
    }
    if (native_pixels[0] < native_mode.width || native_pixels[1] < native_mode.height) {
        native_pixels[0] = native_mode.width;
        native_pixels[1] = native_mode.height;
    }
    if (native_pixels[0] > native_mode.width && !s32_display_pretended()) read_screen_pixels(screen);
    int larger = screen[0] >= native_mode.width && screen[1] >= native_mode.height && screen[0] < native_pixels[0] && screen[1] < native_pixels[1];
    if (wants_retina() && screen[0] && screen[1] && native_pixels[0] > native_mode.width) {
        fit_panel(screen);
        larger = screen[0] > native_mode.width && screen[1] > native_mode.height;
    }
    memcpy(screen_pixels, larger ? screen : native_pixels, sizeof(screen_pixels));
    native_mode.depth = 32;
    camera_strip = 0;
    if ((!s32_headless() && CGDisplayIsBuiltin(CGMainDisplayID())) || getenv("S32_CAMERA_STRIP")) {
        NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
        camera_strip = floor(screen_strip([[NSScreen screens] firstObject]));
        [pool release];
    }
    if (camera_strip < 0 || camera_strip > native_mode.height / 4) camera_strip = 0;
    memcpy(whole_pixels, screen_pixels, sizeof(whole_pixels));
    native_pixels[1] -= (uint32_t)lround(camera_strip * native_pixels[1] / native_mode.height);
    screen_pixels[1] -= (uint32_t)lround(camera_strip * screen_pixels[1] / native_mode.height);
    native_mode.height -= (uint32_t)camera_strip;
    retina = wants_retina() && native_pixels[0] > native_mode.width && screen_pixels[0] > native_mode.width && screen_pixels[1] > native_mode.height;
    /* the strip is a whole number of points, which makes its pixels differ by one between macOS's scalings */
    if (retina && camera_strip > 0 && (screen_pixels[1] + 1) % 4 <= 2) screen_pixels[1] = (screen_pixels[1] + 1) / 4 * 4;
    desktop_mode = retina ? (struct mode){screen_pixels[0], screen_pixels[1], 32} : native_mode;
    if (camera_strip > 0) s32_debug("display: the %.0f points beside the camera are left out", camera_strip);
    if (retina) s32_note("Retina Mode: the program's display is %ux%u, the desktop %ux%u points", desktop_mode.width, desktop_mode.height,
                         native_mode.width, native_mode.height);
    if (!current_mode.width) {
        current_mode = desktop_mode;
        note_mapping();
    }
    note_displays();
}

int s32_display_retina(void)
{
    pthread_mutex_lock(&lock);
    ensure_native();
    pthread_mutex_unlock(&lock);
    return retina;
}

int s32_display_lift(void)
{
    static _Atomic int known;
    if (!known) {
        if (wants_retina()) s32_display_retina();
        known = 1;
    }
    return __atomic_load_n(&desktop_lift, __ATOMIC_ACQUIRE);
}

int s32_display_whole(void) { return retina && switched && is_desktop(&current_mode); }

/* The size of the display that what the program draws or points at is on. */
static struct mode room(void) { return switched ? current_mode : native_mode; }

void s32_display_room(uint32_t *width, uint32_t *height)
{
    pthread_mutex_lock(&lock);
    ensure_native();
    struct mode m = room();
    pthread_mutex_unlock(&lock);
    if (width) *width = m.width;
    if (height) *height = m.height;
}

double s32_display_strip(void)
{
    pthread_mutex_lock(&lock);
    ensure_native();
    double strip = camera_strip;
    pthread_mutex_unlock(&lock);
    return strip;
}

void s32_display_mode(uint32_t *width, uint32_t *height, uint32_t *depth)
{
    pthread_mutex_lock(&lock);
    ensure_native();
    if (width) *width = current_mode.width;
    if (height) *height = current_mode.height;
    if (depth) *depth = current_mode.depth;
    pthread_mutex_unlock(&lock);
}

int s32_display_mode_switched(void)
{
    return switched;
}

int s32_display_pretended(void)
{
    return s32_headless() && getenv("S32_HEADLESS_SCREEN");
}

double s32_display_scale(void)
{
    pthread_mutex_lock(&lock);
    ensure_native();
    double scale = switched || desktop_lift ? 1 : (double)native_pixels[0] / native_mode.width;
    pthread_mutex_unlock(&lock);
    return scale;
}

void s32_display_pixels(uint32_t *width, uint32_t *height)
{
    pthread_mutex_lock(&lock);
    ensure_native();
    *width = screen_pixels[0];
    *height = screen_pixels[1];
    pthread_mutex_unlock(&lock);
}

/* Whether a point of the program's display is at another place of the real one */
int s32_display_mapped(void)
{
    return switched || s32_display_strip() > 0;
}

int s32_title_bar_height(void)
{
    return (int)[NSWindow frameRectForContentRect:NSMakeRect(0, 0, 200, 200) styleMask:NSWindowStyleMaskTitled].size.height - 200;
}

int s32_display_captured(void)
{
    return captured;
}

static int natural_size, sharp_pixels, stretched;

/* The 32Silicon app's settings, unless S32_ENLARGE or S32_SCALING says otherwise */
static void read_scaling(void)
{
    static dispatch_once_t once;
    dispatch_once(&once, ^{
        const char *enlarge = getenv("S32_ENLARGE"), *scaling = getenv("S32_SCALING");
        stretched = enlarge && *enlarge ? !strcmp(enlarge, "stretch")
                                        : s32_saved_setting("EnlargeFullScreen", 1) && s32_saved_setting("StretchFullScreen", 0);
        natural_size = stretched ? 0 : enlarge && *enlarge ? !atoi(enlarge) : !s32_saved_setting("EnlargeFullScreen", 1);
        sharp_pixels = scaling && *scaling ? !strcmp(scaling, "sharp") : s32_saved_setting("SharpPixels", 0);
    });
}

int s32_display_stretched(void)
{
    read_scaling();
    return stretched && switched;
}

int s32_display_sharp(void)
{
    read_scaling();
    return sharp_pixels && switched;
}

void s32_display_picture_in(double width, double height, double frame[4])
{
    read_scaling();
    pthread_mutex_lock(&lock);
    ensure_native();
    struct mode m = room();
    double gw = picture_aspect > 0 ? picture_aspect : m.width;
    double gh = picture_aspect > 0 ? 1 : m.height;
    double scale = fmin(width / gw, height / gh), natural = fmin(m.width / gw, m.height / gh);
    int smaller = natural_size && switched && natural < scale;
    if (smaller) scale = natural;
    frame[2] = gw * scale;
    frame[3] = gh * scale;
    frame[0] = (width - frame[2]) / 2;
    frame[1] = (height - frame[3]) / 2;
    if (smaller) {
        frame[0] = floor(frame[0]);
        frame[1] = floor(frame[1]);
    }
    if ((stretched && switched) || s32_display_whole()) {
        frame[0] = frame[1] = 0;
        frame[2] = width;
        frame[3] = height;
    }
    pthread_mutex_unlock(&lock);
}

void s32_display_host_frame(double frame[4])
{
    pthread_mutex_lock(&lock);
    ensure_native();
    s32_display_picture_in(native_mode.width, native_mode.height, frame);
    frame[1] += camera_strip;
    pthread_mutex_unlock(&lock);
}

void s32_display_set_picture_aspect(double aspect)
{
    pthread_mutex_lock(&lock);
    int changed = aspect != picture_aspect;
    picture_aspect = aspect;
    pthread_mutex_unlock(&lock);
    if (changed && aspect > 0) s32_debug("display: emulated mode shown at the program's %.4f:1 picture", aspect);
    else if (changed) s32_debug("display: emulated mode shown at its own shape");
}

void s32_display_to_guest(double host_x, double host_y, double *guest_x, double *guest_y)
{
    double frame[4];
    s32_display_host_frame(frame);
    uint32_t w, h;
    s32_display_room(&w, &h);
    *guest_x = (host_x - frame[0]) * w / frame[2];
    *guest_y = (host_y - frame[1]) * h / frame[3];
}

void s32_display_to_host(double guest_x, double guest_y, double *host_x, double *host_y)
{
    double frame[4];
    s32_display_host_frame(frame);
    uint32_t w, h;
    s32_display_room(&w, &h);
    *host_x = frame[0] + guest_x * frame[2] / w;
    *host_y = frame[1] + guest_y * frame[3] / h;
}

/* The pointer cannot leave a real display: beside the picture it is at the picture's edge. */
void s32_display_hold_pointer(double *x, double *y)
{
    if (!s32_display_mapped()) return;
    double at[2];
    uint32_t w, h, real[2];
    s32_display_to_host(*x, *y, &at[0], &at[1]);
    s32_display_native(&real[0], &real[1]);
    if (at[0] < 0 || at[1] < 0 || at[0] > real[0] || at[1] > real[1] + s32_display_strip()) return;
    s32_display_room(&w, &h);
    if (*x < 0) *x = 0;
    else if (*x >= w) *x = w - 1;
    if (*y < 0) *y = 0;
    else if (*y >= h) *y = h - 1;
}

void s32_display_add_observer(void (*changed)(void *context), void *context)
{
    pthread_mutex_lock(&lock);
    if (observer_count < 16) observers[observer_count++] = (struct observer){changed, context};
    pthread_mutex_unlock(&lock);
}

static void tell_observers(void)
{
    pthread_mutex_lock(&lock);
    struct observer copy[16];
    int count = observer_count;
    memcpy(copy, observers, sizeof(copy));
    pthread_mutex_unlock(&lock);
    for (int k = 0; k < count; ++k) copy[k].changed(copy[k].context);
}

static void set_mode(struct mode mode)
{
    pthread_mutex_lock(&lock);
    ensure_native();
    int changed = mode.width != current_mode.width || mode.height != current_mode.height ||
                  mode.depth != current_mode.depth;
    current_mode = mode;
    if (changed) picture_aspect = 0;
    note_mapping();
    pthread_mutex_unlock(&lock);
    if (!changed) return;
    static _Atomic int noted;
    if (s32_verbose) s32_debug("display: emulated mode is now %ux%u@%u", mode.width, mode.height, mode.depth);
    else if (atomic_fetch_add(&noted, 1) < 40) s32_note("the program's display is now %ux%u", mode.width, mode.height);
    tell_observers();
}

/* Retina Mode: whether the program fills its display, and needs the whole screen for it. */
static void review(int covers)
{
    pthread_mutex_lock(&lock);
    int before = switched;
    covering = covers;
    note_mapping();
    int changed = before != switched;
    pthread_mutex_unlock(&lock);
    if (!changed) return;
    s32_debug("display: the picture of %ux%u %s", desktop_mode.width, desktop_mode.height, before ? "is gone" : "gets the whole screen");
    tell_observers();
}

void s32_display_review(void)
{
    static int reviewing, again;
    if (!retina) return;
    if (!pthread_main_np()) {
        s32_main_turn(^{ s32_display_review(); });
        review(covering);
        return;
    }
    again = 1;
    if (reviewing) return;
    reviewing = 1;
    for (int k = 0; k < 4 && again; ++k) {
        again = 0;
        review(s32_mode_covered());
    }
    reviewing = 0;
}

/* A place the program has chosen for a window on its display, from the top left. In the middle there is in the middle of the real desktop,
   and what would lie outside that is moved into it. */
int s32_display_pull_in(double *x, double *y, double width, double height)
{
    if (!s32_display_lift()) return 0;
    const double wide = desktop_mode.width, high = desktop_mode.height, left = *x, top = *y, title = 50;
    const int centered = fabs(*x - (wide - width) / 2) < 24;
    if (!centered && *x + width <= native_mode.width && *y + height <= native_mode.height) return 0;
    if ((width >= wide && height >= high) || *x >= wide || *y >= high || *x + width <= 0 || *y + height <= 0) return 0;
    if (centered) *x = (native_mode.width - width) / 2;
    else if (*x + width > native_mode.width) *x = native_mode.width - width;
    if (centered && high > height) *y *= (native_mode.height - height) / (high - height);
    else if (*y + height > native_mode.height) *y = native_mode.height - height;
    *x = floor(fmax(*x, fmin(left, 0)));
    *y = floor(fmax(*y, fmin(top, title)));
    return 1;
}

static void tell_reconfiguration(uint32_t flags)
{
    uint32_t args[32][3];
    pthread_mutex_lock(&lock);
    int count = reconfiguration_count;
    uint32_t callbacks[32];
    for (int k = 0; k < count; ++k) {
        callbacks[k] = reconfiguration[k].callback;
        args[k][0] = s32_shown_main_display();
        args[k][1] = flags;
        args[k][2] = reconfiguration[k].user;
    }
    pthread_mutex_unlock(&lock);
    for (int k = 0; k < count; ++k) cpu_call(callbacks[k], args[k], 3);
}

void s32_display_switch(uint32_t width, uint32_t height, uint32_t depth)
{
    struct mode mode = {width, height, depth == 16 ? 16 : 32}, now;
    s32_display_mode(&now.width, &now.height, &now.depth);
    int changes = memcmp(&mode, &now, sizeof(mode)) != 0;
    if (changes) tell_reconfiguration(kCGDisplayBeginConfigurationFlag);
    s32_make_room_when_left();
    set_mode(mode);
    if (changes) tell_reconfiguration(kCGDisplaySetModeFlag | kCGDisplayDesktopShapeChangedFlag);
}

static void put_int(CFMutableDictionaryRef dict, CFStringRef key, int32_t value)
{
    CFNumberRef number = CFNumberCreate(NULL, kCFNumberSInt32Type, &value);
    CFDictionarySetValue(dict, key, number);
    CFRelease(number);
}

struct cached_mode {
    struct mode mode;
    CFDictionaryRef dict;
    uint32_t guest;
};

static struct cached_mode cached_modes[128];
static int cached_mode_count;

static struct cached_mode *mode_entry(struct mode mode)
{
    pthread_mutex_lock(&lock);
    for (int k = 0; k < cached_mode_count; ++k) {
        if (!memcmp(&cached_modes[k].mode, &mode, sizeof(mode))) {
            pthread_mutex_unlock(&lock);
            return &cached_modes[k];
        }
    }
    if (cached_mode_count == 128) {
        pthread_mutex_unlock(&lock);
        return &cached_modes[0];
    }
    CFMutableDictionaryRef dict = CFDictionaryCreateMutable(NULL, 0, &kCFTypeDictionaryKeyCallBacks,
                                                            &kCFTypeDictionaryValueCallBacks);
    put_int(dict, CFSTR("Width"), (int32_t)mode.width);
    put_int(dict, CFSTR("Height"), (int32_t)mode.height);
    put_int(dict, CFSTR("BitsPerPixel"), (int32_t)mode.depth);
    put_int(dict, CFSTR("BitsPerSample"), mode.depth == 16 ? 5 : 8);
    put_int(dict, CFSTR("SamplesPerPixel"), 3);
    put_int(dict, CFSTR("Mode"), cached_mode_count + 1);
    put_int(dict, CFSTR("IODisplayModeID"), cached_mode_count + 1);
    put_int(dict, CFSTR("IOFlags"), 7);
    put_int(dict, CFSTR("kCGDisplayBytesPerRow"), (int32_t)(mode.width * mode.depth / 8));
    double refresh = 60.0;
    CFNumberRef rate = CFNumberCreate(NULL, kCFNumberDoubleType, &refresh);
    CFDictionarySetValue(dict, CFSTR("RefreshRate"), rate);
    CFRelease(rate);
    CFDictionarySetValue(dict, CFSTR("UsableForDesktopGUI"), kCFBooleanTrue);
    CFDictionarySetValue(dict, CFSTR("kCGDisplayModeIsSafeForHardware"), kCFBooleanTrue);
    CFDictionarySetValue(dict, CFSTR("kCGDisplayModeIsStretched"), kCFBooleanFalse);
    CFDictionarySetValue(dict, CFSTR("kCGDisplayModeIsInterlaced"), kCFBooleanFalse);
    CFDictionarySetValue(dict, CFSTR("kCGDisplayModeIsTelevisionOutput"), kCFBooleanFalse);
    struct cached_mode *entry = &cached_modes[cached_mode_count++];
    *entry = (struct cached_mode){mode, dict, s32_cf_to_guest(dict)};
    pthread_mutex_unlock(&lock);
    return entry;
}

const void *s32_display_mode_dictionary(uint32_t width, uint32_t height, uint32_t depth)
{
    return mode_entry((struct mode){width, height, depth})->dict;
}

static uint32_t mode_dictionary(struct mode mode)
{
    return mode_entry(mode)->guest;
}

static int read_int(CFDictionaryRef dict, CFStringRef key, int32_t *value)
{
    CFTypeRef number = CFDictionaryGetValue(dict, key);
    return number && CFGetTypeID(number) == CFNumberGetTypeID() &&
           CFNumberGetValue((CFNumberRef)number, kCFNumberSInt32Type, value);
}

static struct mode current(void)
{
    struct mode m;
    s32_display_mode(&m.width, &m.height, &m.depth);
    return m;
}

static int valid_size(uint32_t width, uint32_t height)
{
    return width >= 160 && height >= 120 && width <= 8192 && height <= 8192;
}

static uint32_t main_display;
static uint64_t main_display_until;
static uint32_t given_modes;

/* The real display has another size now: a monitor was connected, or macOS keeps a program off the camera's place. */
static void read_native_again(void)
{
    CGRect bounds = CGDisplayBounds(CGMainDisplayID());
    pthread_mutex_lock(&lock);
    struct mode before = native_mode, told = desktop_mode;
    double strip = camera_strip;
    if (!before.width || bounds.size.width <= 0 || bounds.size.height <= 0) {
        pthread_mutex_unlock(&lock);
        return;
    }
    native_mode.width = 0;
    ensure_native();
    int size = memcmp(&told, &desktop_mode, sizeof(told)) != 0;
    int changed = size || memcmp(&before, &native_mode, sizeof(before)) || strip != camera_strip;
    int follows = !switched || (current_mode.width == told.width && current_mode.height == told.height);
    struct mode now = {desktop_mode.width, desktop_mode.height, current_mode.depth};
    if (follows) current_mode = now;
    note_mapping();
    if (changed) given_modes = 0;
    pthread_mutex_unlock(&lock);
    if (!changed) return;
    s32_debug("display: the real one is now %ux%u", now.width, now.height);
    if (follows && size) tell_reconfiguration(kCGDisplayBeginConfigurationFlag);
    tell_observers();
    if (follows && size) tell_reconfiguration(kCGDisplaySetModeFlag | kCGDisplayDesktopShapeChangedFlag);
}

static void main_display_changed(CGDirectDisplayID display, CGDisplayChangeSummaryFlags flags, void *context)
{
    __atomic_store_n(&main_display_until, 0, __ATOMIC_RELEASE);
    if (!(flags & kCGDisplayBeginConfigurationFlag) && !s32_headless())
        s32_main_turn(^{ read_native_again(); });
}

uint32_t s32_main_display_id(void)
{
    static int registered;
    uint64_t now = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    if (now < __atomic_load_n(&main_display_until, __ATOMIC_ACQUIRE)) return __atomic_load_n(&main_display, __ATOMIC_RELAXED);
    if (!__atomic_exchange_n(&registered, 1, __ATOMIC_ACQ_REL))
        CGDisplayRegisterReconfigurationCallback(main_display_changed, NULL);
    uint32_t id = (uint32_t)CGMainDisplayID();
    __atomic_store_n(&main_display, id, __ATOMIC_RELAXED);
    __atomic_store_n(&main_display_until, now + 100000000, __ATOMIC_RELEASE);
    return id;
}

enum { SHOWN_DISPLAYS = 0x04270000, SHOWN_MASK = 0xffff0000 };

uint32_t s32_shown_display(uint32_t host) { return host && !(host & SHOWN_MASK) ? SHOWN_DISPLAYS | host : host; }
uint32_t s32_host_display(uint32_t shown) { return (shown & SHOWN_MASK) == SHOWN_DISPLAYS ? shown & ~SHOWN_MASK : shown; }

static _Atomic uint32_t given_displays[8];

uint32_t s32_shown_main_display(void)
{
    uint32_t id = s32_main_display_id();
    for (int k = 0; k < 8; ++k) {
        uint32_t empty = 0;
        if (given_displays[k] == id || atomic_compare_exchange_strong(&given_displays[k], &empty, id)) break;
    }
    return s32_shown_display(id);
}

/* 0 stands for the main display, and a program may still use the main display's number from before
   the user connected another one. */
int s32_is_display(uint32_t id)
{
    id = s32_host_display(id);
    if (!id || id == s32_main_display_id()) return 1;
    for (int k = 0; k < 8; ++k)
        if (given_displays[k] == id) return 1;
    CGDirectDisplayID online[16];
    uint32_t n = 0;
    CGGetOnlineDisplayList(16, online, &n);
    for (uint32_t k = 0; k < n; ++k)
        if (online[k] == id) return 1;
    return 0;
}

static struct mode mode_of(uint32_t id)
{
    struct mode none = {0, 0, 0}, m;
    s32_display_mode(&m.width, &m.height, &m.depth);
    return s32_is_display(id) ? m : none;
}

BRIDGE(b_CGMainDisplayID) { R32(c, s32_shown_main_display()); }
BRIDGE(b_CGDisplayPrimaryDisplay) { R32(c, A(c, 0) && s32_is_display(A(c, 0)) ? s32_shown_main_display() : kCGNullDirectDisplay); }
BRIDGE(b_is_display) { R32(c, s32_is_display(A(c, 0))); }

static void display_list(struct gcall *c, unsigned max_index, int matches)
{
    uint32_t max = A(c, max_index), list = A(c, max_index + 1), count = A(c, max_index + 2);
    if (list && max) gw32(list, matches ? s32_shown_main_display() : kCGNullDirectDisplay);
    if (count) gw32(count, matches ? 1 : 0);
    R32(c, kCGErrorSuccess);
}

BRIDGE(b_CGGetActiveDisplayList) { display_list(c, 0, 1); }

BRIDGE(b_CGGetDisplaysWithRect)
{
    struct mode m = current();
    float x = AF(c, 0), y = AF(c, 1), w = AF(c, 2), h = AF(c, 3);
    int hit = x < m.width && y < m.height && x + w > 0 && y + h > 0;
    display_list(c, 4, hit);
}

BRIDGE(b_CGGetDisplaysWithPoint)
{
    struct mode m = current();
    float x = AF(c, 0), y = AF(c, 1);
    display_list(c, 2, x >= 0 && y >= 0 && x < m.width && y < m.height);
}

BRIDGE(b_CGGetDisplaysWithOpenGLDisplayMask)
{
    display_list(c, 1, (A(c, 0) & CGDisplayIDToOpenGLDisplayMask(s32_host_display(s32_shown_main_display()))) != 0);
}

BRIDGE(b_CGDisplayBounds)
{
    struct mode m = mode_of(A(c, 1));
    float rect[4] = {0, 0, (float)m.width, (float)m.height};
    if (A(c, 0)) memcpy(g2h(A(c, 0)), rect, sizeof(rect));
    c->pop = 4;
    R32(c, A(c, 0));
}

BRIDGE(b_CGDisplayPixelsWide) { R32(c, mode_of(A(c, 0)).width); }
BRIDGE(b_CGDisplayPixelsHigh) { R32(c, mode_of(A(c, 0)).height); }
BRIDGE(b_CGDisplayBitsPerPixel) { R32(c, mode_of(A(c, 0)).depth); }
BRIDGE(b_CGDisplayBitsPerSample)
{
    uint32_t depth = mode_of(A(c, 0)).depth;
    R32(c, !depth ? 0 : depth == 16 ? 5 : 8);
}
BRIDGE(b_CGDisplaySamplesPerPixel) { R32(c, s32_is_display(A(c, 0)) ? 3 : 0); }
BRIDGE(b_CGDisplayBytesPerRow)
{
    struct mode m = mode_of(A(c, 0));
    R32(c, m.width * m.depth / 8);
}
BRIDGE(b_CGDisplayCurrentMode) { R32(c, s32_is_display(A(c, 0)) ? mode_dictionary(current()) : 0); }

static const uint32_t standard_sizes[][2] = {
    {640, 480}, {800, 600}, {1024, 640}, {1024, 768}, {1152, 864}, {1280, 720}, {1280, 800}, {1280, 960},
    {1280, 1024}, {1344, 840}, {1366, 768}, {1440, 900}, {1600, 900}, {1600, 1000}, {1600, 1200},
    {1680, 1050}, {1920, 1080}, {1920, 1200}, {2048, 1280}, {2560, 1440}, {2560, 1600}, {2880, 1800}, {3840, 2160},
};

/* The whole screen with the place beside the camera was offered until 0.4.0, and programs have saved it. Mini Ninjas goes to
   800 x 600 in a window when its size is gone. A program that takes the largest mode would get a smaller picture from it. */
int s32_display_saved_whole(uint32_t size[2])
{
    static uint32_t whole[2], found[2];
    static unsigned noted;
    pthread_mutex_lock(&lock);
    ensure_native();
    if (memcmp(whole, whole_pixels, sizeof(whole))) {
        memcpy(whole, whole_pixels, sizeof(whole));
        found[0] = noted = 0;
    }
    const uint32_t sizes[2][2] = {{whole[0], whole[1]}, {native_mode.width, native_mode.height + (uint32_t)camera_strip}};
    unsigned now = s32_settings_noted() + 1;
    for (int k = 0; k < 2 && camera_strip > 0 && now != noted && !found[0]; ++k)
        if (s32_settings_name(sizes[k][0], sizes[k][1])) memcpy(found, sizes[k], sizeof(found));
    noted = now;
    memcpy(size, found, sizeof(found));
    pthread_mutex_unlock(&lock);
    return size[0] != 0;
}

/* Up to the pixels of a Retina display, whose desktop is smaller: a picture larger than the desktop is scaled to it when shown. */
static int size_list(uint32_t out[][2], int max)
{
    pthread_mutex_lock(&lock);
    ensure_native();
    int n = 0;
    const size_t standard = sizeof(standard_sizes) / sizeof(standard_sizes[0]);
    uint32_t own[3][2] = {{native_mode.width, native_mode.height}, {screen_pixels[0], screen_pixels[1]}};
    const size_t count = standard + 2 + (size_t)s32_display_saved_whole(own[2]);
    for (size_t k = 0; k < count && n < max; ++k) {
        const uint32_t *size = k < standard ? standard_sizes[k] : own[k - standard];
        int seen = k < standard + 2 && (size[0] > screen_pixels[0] || size[1] > screen_pixels[1]);
        for (int j = 0; j < n && !seen; ++j) seen = out[j][0] == size[0] && out[j][1] == size[1];
        if (seen) continue;
        out[n][0] = size[0];
        out[n++][1] = size[1];
    }
    pthread_mutex_unlock(&lock);
    return n;
}

int s32_display_sizes(uint32_t sizes[][2], int max)
{
    return size_list(sizes, max);
}

void s32_display_native(uint32_t *width, uint32_t *height)
{
    pthread_mutex_lock(&lock);
    ensure_native();
    if (width) *width = native_mode.width;
    if (height) *height = native_mode.height;
    pthread_mutex_unlock(&lock);
}

void s32_display_desktop(uint32_t *width, uint32_t *height)
{
    pthread_mutex_lock(&lock);
    ensure_native();
    if (width) *width = desktop_mode.width;
    if (height) *height = desktop_mode.height;
    pthread_mutex_unlock(&lock);
}

static uint32_t available_modes(void)
{
    static int given;
    pthread_mutex_lock(&lock);
    uint32_t sizes[64][2];
    int n = size_list(sizes, 64);
    if (!given_modes || n != given) {
        given = n;
        CFMutableArrayRef objects = CFArrayCreateMutable(NULL, 0, &kCFTypeArrayCallBacks);
        for (int k = 0; k < n; ++k) {
            for (uint32_t depth = 32; depth >= 16; depth -= 16)
                CFArrayAppendValue(objects, mode_entry((struct mode){sizes[k][0], sizes[k][1], depth})->dict);
        }
        given_modes = s32_cf_to_guest(objects);
    }
    uint32_t guest = given_modes;
    pthread_mutex_unlock(&lock);
    return guest;
}

BRIDGE(b_CGDisplayAvailableModes) { R32(c, s32_is_display(A(c, 0)) ? available_modes() : 0); }

static uint32_t best_mode(uint32_t display, uint32_t depth, uint32_t width, uint32_t height, uint32_t exact_out)
{
    if (!s32_is_display(display)) {
        if (exact_out) gw32(exact_out, 0);
        return 0;
    }
    int ok = valid_size(width, height);
    if (depth != 16 && depth != 32) depth = depth <= 16 ? 16 : 32;
    if (exact_out) gw32(exact_out, ok);
    return mode_dictionary(ok ? (struct mode){width, height, depth} : current());
}

BRIDGE(b_CGDisplayBestModeForParameters) { R32(c, best_mode(A(c, 0), A(c, 1), A(c, 2), A(c, 3), A(c, 4))); }
BRIDGE(b_CGDisplayBestModeForParametersAndRefreshRate) { R32(c, best_mode(A(c, 0), A(c, 1), A(c, 2), A(c, 3), A(c, 6))); }

BRIDGE(b_CGDisplaySwitchToMode)
{
    CFDictionaryRef dict = (CFDictionaryRef)s32_cf_from_guest(A(c, 1));
    int32_t w = 0, h = 0, depth = 32;
    if (!s32_is_display(A(c, 0)) || !dict || CFGetTypeID(dict) != CFDictionaryGetTypeID() || !read_int(dict, CFSTR("Width"), &w) ||
        !read_int(dict, CFSTR("Height"), &h) || !valid_size((uint32_t)w, (uint32_t)h)) {
        s32_note("the program asks for %dx%d on display %x, which is refused", w, h, A(c, 0));
        R32(c, kCGErrorFailure);
        return;
    }
    read_int(dict, CFSTR("BitsPerPixel"), &depth);
    s32_display_switch((uint32_t)w, (uint32_t)h, (uint32_t)depth);
    R32(c, kCGErrorSuccess);
}

/* AppKit would move it down to make room for the menu bar */
@interface S32BlackWindow : NSWindow
@end

static NSRect picture_frame(void);

@implementation S32BlackWindow
- (NSRect)constrainFrameRect:(NSRect)frame toScreen:(NSScreen *)screen { return frame; }
/* The pointer cannot leave a real display, so a click beside the picture is one at its edge. */
- (void)sendEvent:(NSEvent *)event
{
    static const NSEventMask pointer = NSEventMaskLeftMouseDown | NSEventMaskLeftMouseUp | NSEventMaskLeftMouseDragged | NSEventMaskRightMouseDown |
                                       NSEventMaskRightMouseUp | NSEventMaskRightMouseDragged | NSEventMaskOtherMouseDown | NSEventMaskOtherMouseUp |
                                       NSEventMaskOtherMouseDragged | NSEventMaskMouseMoved | NSEventMaskScrollWheel;
    NSWindow *game = pointer & NSEventMaskFromType([event type]) ? s32_display_game_window() : nil;
    if ([event type] == NSEventTypeMouseMoved && ![game acceptsMouseMovedEvents]) game = nil;
    if (!game) {
        [super sendEvent:event];
        return;
    }
    NSRect in = picture_frame();
    NSPoint p = [self convertPointToScreen:[event locationInWindow]];
    p.x = fmax(NSMinX(in), fmin(p.x, NSMaxX(in) - 1));
    p.y = fmax(NSMinY(in) + 1, fmin(p.y, NSMaxY(in)));
    p = [game convertPointFromScreen:p];
    if ([event type] == NSEventTypeScrollWheel) {
        NSView *content = [game contentView];
        [[([content superview] ?: content) hitTest:p] scrollWheel:event];
        return;
    }
    NSEvent *there = [NSEvent mouseEventWithType:[event type] location:p modifierFlags:[event modifierFlags] timestamp:[event timestamp]
                                    windowNumber:[game windowNumber] context:nil eventNumber:[event eventNumber]
                                      clickCount:[event clickCount] pressure:[event pressure]];
    CGEventRef whole = CGEventCreateCopy([there CGEvent]);
    if (whole) {
        static const CGEventField kept[] = {kCGMouseEventDeltaX, kCGMouseEventDeltaY, kCGMouseEventButtonNumber};
        for (int k = 0; k < 3; ++k) CGEventSetIntegerValueField(whole, kept[k], CGEventGetIntegerValueField([event CGEvent], kept[k]));
        CGEventSetIntegerValueField(whole, kCGMouseEventWindowUnderMousePointer, [game windowNumber]);
        CGEventSetIntegerValueField(whole, kCGMouseEventWindowUnderMousePointerThatCanHandleThisEvent, [game windowNumber]);
        NSEvent *made = [NSEvent eventWithCGEvent:whole];
        CFRelease(whole);
        if ([made window] == game) there = made;
    }
    [game sendEvent:there];
}
@end

@interface S32MenuBarWatch : NSObject
@end

@implementation S32MenuBarWatch
- (void)observeValueForKeyPath:(NSString *)path ofObject:(id)object change:(NSDictionary *)change context:(void *)context
{
    s32_main_turn(^{ s32_display_check_cover(); });
}
@end

static NSWindow *shield, *bars[4];
static int shield_on, covered;

int s32_display_is_shield(NSWindow *window)
{
    if (!window) return 0;
    for (int k = 0; k < 4; ++k) {
        if (window == bars[k]) return 1;
    }
    return window == shield;
}

/* The screen that stands for the emulated display. [NSScreen mainScreen] is the one with the keyboard focus. */
static NSRect main_display_frame(void)
{
    return [[[NSScreen screens] firstObject] frame];
}

static NSRect picture_frame(void)
{
    double f[4];
    s32_display_host_frame(f);
    NSRect full = main_display_frame();
    return NSMakeRect(full.origin.x + f[0], NSMaxY(full) - f[1] - f[3], f[2], f[3]);
}

/* Beside a camera, the covers stay while another program is in front, for as long as the game's own window does. Without them,
   its title bar shows there: Mini Ninjas waits like that while macOS asks whether it may read its disk image. */
static int covers_stay(void)
{
    return s32_display_strip() > 0;
}

/* Some games never take the event that tells them they are left (Equilibrio). So while the program is active, macOS is to
   hide the black windows by itself; once the program has been told, they may stay. */
static int hides_when_left(void)
{
    return !covers_stay() || [NSApp isActive];
}

static NSWindow *black_window(void)
{
    NSWindow *window = [[S32BlackWindow alloc] initWithContentRect:main_display_frame()
                                                         styleMask:NSWindowStyleMaskBorderless
                                                           backing:NSBackingStoreBuffered
                                                             defer:NO];
    [window setBackgroundColor:[NSColor blackColor]];
    [window setOpaque:YES];
    [window setAcceptsMouseMovedEvents:YES];
    [window setReleasedWhenClosed:NO];
    return window;
}

static NSWindow *largest_window(void)
{
    NSWindow *game = nil;
    CGFloat area = 0;
    for (NSWindow *w in [NSApp windows]) {
        if (s32_display_is_shield(w) || ![w isVisible] || s32_cgl_gone_with_picture(w)) continue;
        NSRect f = [w frame];
        if (f.size.width * f.size.height > area) {
            area = f.size.width * f.size.height;
            game = w;
        }
    }
    return game;
}

/* A window that fills the screen needs its title bar where only the user's setting hides the menu bar. */
static int wants_full_screen(NSWindow *game)
{
    return switched || captured || [game level] > NSMainMenuWindowLevel || s32_menu_bar_hidden_by_program();
}

/* The room around a picture, where the parts of a game's windows that lie outside its screen would show: often a title bar. */
static void place_bars(NSWindow *game)
{
    NSRect all = main_display_frame(), p = picture_frame();
    int above = s32_display_strip() > 0 && game && [game styleMask] & NSWindowStyleMaskTitled && NSMaxY([game frame]) > NSMaxY(p) + 0.5;
    int title = above && (switched || (s32_display_covered_by(game) && wants_full_screen(game))); /* beside the camera, in any mode */
    int on = shield_on && game && (title || (switched && (s32_mode_window_spills(game) || (natural_size && !NSContainsRect([game frame], all)))));
    NSRect sides[4] = {
        {{NSMinX(all), NSMaxY(p)}, {NSWidth(all), NSMaxY(all) - NSMaxY(p)}},
        {{NSMinX(all), NSMinY(all)}, {NSWidth(all), NSMinY(p) - NSMinY(all)}},
        {{NSMinX(all), NSMinY(p)}, {NSMinX(p) - NSMinX(all), NSHeight(p)}},
        {{NSMaxX(p), NSMinY(p)}, {NSMaxX(all) - NSMaxX(p), NSHeight(p)}},
    };
    for (int k = 0; k < 4; ++k) {
        if (!on || sides[k].size.width <= 0 || sides[k].size.height <= 0) {
            [bars[k] orderOut:nil];
            continue;
        }
        if (!bars[k]) {
            bars[k] = black_window();
            [bars[k] setCollectionBehavior:NSWindowCollectionBehaviorTransient | NSWindowCollectionBehaviorIgnoresCycle]; /* at any level */
        }
        [bars[k] setHidesOnDeactivate:hides_when_left()];
        [bars[k] setFrame:sides[k] display:YES];
        int left = covers_stay() && ![NSApp isActive]; /* then no higher than the game, which other programs' windows may cover */
        [bars[k] setLevel:[game level] + !left];
        if (left) [bars[k] orderWindow:NSWindowAbove relativeTo:[game windowNumber]];
        else if (![bars[k] isVisible]) [bars[k] orderFront:nil];
    }
}

/* Another program is in front, and its windows are above the game's. */
static int lies_below(NSWindow *game)
{
    return game && s32_display_covered_by(game) && [game level] <= NSNormalWindowLevel;
}

/* macOS rounds the corners of a window with a title bar, also where it is a game's whole screen, and cuts the picture there.
   The setting SquareCorners, or S32_SQUARE_CORNERS=1, leaves them square while the window covers the program's display. A radius of 0 stands for the usual one. */
@interface NSWindow (S32CornerRadius)
- (void)_setCornerRadius:(double)radius;
@end

static void square_corners(NSWindow *game)
{
    static char key;
    static int wants = -1;
    if (wants < 0) {
        const char *square = getenv("S32_SQUARE_CORNERS");
        wants = (square && *square ? atoi(square) != 0 : s32_saved_setting("SquareCorners", 0)) &&
                [NSWindow instancesRespondToSelector:@selector(_setCornerRadius:)];
    }
    if (!wants) return;
    for (NSWindow *w in [NSApp windows]) {
        int squared = objc_getAssociatedObject(w, &key) != nil;
        int square = w == game && [w styleMask] & NSWindowStyleMaskTitled && s32_display_covered_by(w);
        if (squared == square) continue;
        objc_setAssociatedObject(w, &key, square ? @YES : nil, OBJC_ASSOCIATION_RETAIN_NONATOMIC);
        [w _setCornerRadius:square ? 0.01 : 0];
    }
}

static void place_shield(void)
{
    if (!shield_on) return;
    NSWindow *game = largest_window();
    [shield setFrame:main_display_frame() display:NO];
    [shield setHidesOnDeactivate:hides_when_left()];
    if (s32_headless()) return;
    if (covers_stay() && ![NSApp isActive] && !lies_below(game)) {
        [shield orderOut:nil];
        place_bars(nil);
        return;
    }
    place_bars(game);
    NSInteger level = game ? [game level] : NSNormalWindowLevel;
    if ([shield level] != level) [shield setLevel:level]; /* also brings it to the front of its level, and that may come later than the order */
    if (game) [shield orderWindow:NSWindowBelow relativeTo:[game windowNumber]];
    else [shield orderFront:nil];
}

/* When a program becomes active, macOS can bring its windows forward in another order after place_shield. */
static void check_order(void)
{
    static int checking;
    NSWindow *game = shield_on && !checking && !s32_headless() ? largest_window() : nil;
    if (!game) return;
    for (NSNumber *number in [NSWindow windowNumbersWithOptions:0]) {
        if ([number integerValue] == [game windowNumber]) return;
        if ([number integerValue] != [shield windowNumber]) continue;
        s32_debug("display: the black cover was in front of the program's window");
        checking = 1;
        place_shield();
        checking = 0;
        return;
    }
}

/* Some games hide their window a while after they were left. The covers must not stay behind without it. */
static void watch_while_left(void)
{
    static int watching;
    if (watching) return;
    watching = 1;
    s32_main_turn_after(1, ^{
        watching = 0;
        if ([NSApp isActive] || !shield_on || !covers_stay()) return;
        if ([shield isVisible] != lies_below(largest_window())) place_shield();
        watch_while_left();
    });
}

/* AppKit and the program hide windows of their own at about the same time */
static void place_shield_soon(void)
{
    static const double after[] = {0, 0.1, 0.5};
    if (!covers_stay()) return;
    for (int k = 0; k < 3; ++k) s32_main_turn_after(after[k], ^{ place_shield(); });
    watch_while_left();
}

static void check_order_soon(void)
{
    static const double after[] = {0, 0.1, 0.5, 2};
    for (int k = 0; k < 4; ++k) s32_main_turn_after(after[k], ^{ check_order(); });
}

void s32_display_order_cover(void)
{
    s32_main_turn(^{ place_shield(); });
}

static void update_shield(void)
{
    shield_on = captured || covered;
    if (!shield_on) {
        [shield orderOut:nil];
        place_bars(nil);
        return;
    }
    if (!shield) {
        [[NSNotificationCenter defaultCenter] addObserverForName:NSWindowDidBecomeKeyNotification object:nil
                                                           queue:nil usingBlock:^(NSNotification *n) { place_shield(); }];
        [[NSNotificationCenter defaultCenter] addObserverForName:NSApplicationDidBecomeActiveNotification object:nil
                                                           queue:nil usingBlock:^(NSNotification *n) { place_shield_soon(); check_order_soon(); }];
        [[NSNotificationCenter defaultCenter] addObserverForName:NSApplicationDidResignActiveNotification object:nil
                                                           queue:nil usingBlock:^(NSNotification *n) { place_shield_soon(); }];
        shield = black_window();
    }
    place_shield();
    check_order_soon();
}

int s32_display_covered_by(NSWindow *window)
{
    return !s32_display_is_shield(window) && [window isVisible] && NSContainsRect(NSInsetRect([window frame], -1, -1), picture_frame());
}

NSWindow *s32_display_game_window(void)
{
    NSWindow *game = largest_window();
    return game && s32_display_covered_by(game) ? game : nil;
}

/* The menu bar lies beside the camera, above the program's display. A game that covers its display wants that place black. */
static int hides_menu_bar(NSWindow *window)
{
    if ([window styleMask] & NSWindowStyleMaskFullScreen) return 0;
    return [window level] > NSMainMenuWindowLevel || ![NSMenu menuBarVisible];
}

static void follow_menu_bar(void)
{
    static id<NSObject> watched;
    if (watched || !NSApp) return;
    watched = [NSApp retain];
    [NSApp addObserver:[S32MenuBarWatch new] forKeyPath:@"currentSystemPresentationOptions" options:0 context:NULL];
}

void s32_display_check_cover(void)
{
    s32_display_review();
    if (s32_headless() || ![NSThread isMainThread]) return;
    int now = 0, strip = s32_display_strip() > 0;
    if ((switched || strip) && [[NSScreen screens] count]) {
        for (NSWindow *w in [NSApp windows]) now |= s32_display_covered_by(w) && (switched || hides_menu_bar(w));
    }
    if (strip) follow_menu_bar();
    s32_cgl_show_uncovered_windows();
    if (shield_on && covers_stay() && ![NSApp isActive]) place_shield();
    else if (shield_on) place_bars(largest_window());
    square_corners(shield_on && switched ? largest_window() : nil);
    if (shield_on) check_order();
    if (now == covered) return;
    covered = now;
    if (!captured) update_shield(); /* at once: until then the title bar shows */
}

static void capture(void)
{
    if (captured) return;
    captured = 1;
    s32_display_review();
    s32_main_turn(^{ update_shield(); });
    s32_screen_memory_hold(1);
    if (!s32_headless()) s32_main_turn(^{ s32_make_room_when_left(); });
}

static int release_capture(void)
{
    if (!captured) return 0;
    captured = 0;
    s32_main_turn(^{ update_shield(); });
    s32_screen_memory_hold(0);
    ensure_native();
    s32_display_review();
    set_mode(desktop_mode);
    return 1;
}

BRIDGE(b_CGDisplayCapture)
{
    if (s32_is_display(A(c, 0))) capture();
    R32(c, kCGErrorSuccess);
}

BRIDGE(b_CGCaptureAllDisplays)
{
    capture();
    R32(c, kCGErrorSuccess);
}

BRIDGE(b_CGDisplayRelease)
{
    R32(c, s32_is_display(A(c, 0)) && release_capture() ? kCGErrorSuccess : kCGErrorIllegalArgument);
}

BRIDGE(b_CGReleaseAllDisplays) { R32(c, release_capture() ? kCGErrorSuccess : kCGErrorFailure); }
BRIDGE(b_CGDisplayIsCaptured) { R32(c, captured && s32_is_display(A(c, 0))); }
BRIDGE(b_CGShieldingWindowLevel) { R32(c, (uint32_t)CGShieldingWindowLevel()); }
BRIDGE(b_CGShieldingWindowID)
{
    R32(c, !captured || !s32_is_display(A(c, 0)) ? 0 : shield ? (uint32_t)[shield windowNumber] : 1);
}
BRIDGE(b_CGWindowLevelForKey) { R32(c, (uint32_t)CGWindowLevelForKey((CGWindowLevelKey)A(c, 0))); }
BRIDGE(b_CGDisplayIDToOpenGLDisplayMask)
{
    R32(c, s32_is_display(A(c, 0)) ? CGDisplayIDToOpenGLDisplayMask(s32_main_display_id()) : 0);
}
BRIDGE(b_CGOpenGLDisplayMaskToDisplayID)
{
    R32(c, A(c, 0) & CGDisplayIDToOpenGLDisplayMask(s32_main_display_id()) ? s32_shown_main_display() : kCGNullDirectDisplay);
}
BRIDGE(b_CGDisplayMirrorsDisplay) { R32(c, s32_is_display(A(c, 0)) ? kCGNullDirectDisplay : UINT32_MAX); }
BRIDGE(b_none_available) { R32(c, kCGErrorNoneAvailable); }
BRIDGE(b_zero) { R32(c, 0); }

BRIDGE(b_CGDisplayBeamPosition)
{
    uint32_t lines = mode_of(A(c, 0)).height;
    uint64_t frame = 1000000000ull / 60, at = clock_gettime_nsec_np(CLOCK_UPTIME_RAW) % frame;
    R32(c, (uint32_t)(at * (lines + lines / 24) / frame));
}

BRIDGE(b_CGDisplayWaitForBeamPositionOutsideLines)
{
    uint32_t lines = mode_of(A(c, 0)).height, upper = A(c, 1), lower = A(c, 2);
    R32(c, upper > lower || (!upper && lines && lower >= lines - 1) ? kCGErrorIllegalArgument : 0);
}
BRIDGE(b_CGDisplayBaseAddress) { R32(c, s32_is_display(A(c, 0)) ? s32_screen_memory() : 0); }
BRIDGE(b_CGDisplayAddressForPosition)
{
    struct mode m = mode_of(A(c, 0));
    uint32_t base = s32_is_display(A(c, 0)) ? s32_screen_memory() : 0;
    int inside = (int32_t)A(c, 1) >= 0 && (int32_t)A(c, 2) >= 0 && A(c, 1) < m.width && A(c, 2) < m.height;
    R32(c, base && inside ? base + (A(c, 2) * m.width + A(c, 1)) * (m.depth / 8) : 0);
}

static void run_on_main(void (^block)(void)) { s32_main_now(block); }

static int hidden_by_app, obscured;
static double obscured_h, obscured_v;

static void hide_on_display(int hide)
{
    if (hide) CGDisplayHideCursor(kCGDirectMainDisplay);
    s32_cursor_image_hide(hide);
    if (!hide) CGDisplayShowCursor(kCGDirectMainDisplay);
}

void s32_cursor_hide(int by_app)
{
    if (cursor_hidden++ || s32_headless()) return;
    hidden_by_app = by_app;
    run_on_main(^{
        if (by_app) [NSCursor hide];
        else hide_on_display(1);
    });
}

void s32_cursor_show(int fully)
{
    if (fully) obscured = 0;
    if (!cursor_hidden) return;
    cursor_hidden = fully ? 0 : cursor_hidden - 1;
    if (cursor_hidden || s32_headless()) return;
    run_on_main(^{
        if (hidden_by_app) [NSCursor unhide];
        else hide_on_display(0);
    });
}

void s32_cursor_obscure(void)
{
    obscured = 1;
    carbon_live_mouse(&obscured_h, &obscured_v);
    if (!s32_headless()) [NSCursor setHiddenUntilMouseMoves:YES];
}

BRIDGE(b_CGDisplayHideCursor)
{
    s32_cursor_hide(0);
    R32(c, kCGErrorSuccess);
}

BRIDGE(b_CGDisplayShowCursor)
{
    s32_cursor_show(0);
    R32(c, kCGErrorSuccess);
}

BRIDGE(b_CGCursorIsVisible)
{
    if (obscured) {
        double h, v;
        carbon_live_mouse(&h, &v);
        obscured = h == obscured_h && v == obscured_v;
    }
    R32(c, !cursor_hidden && !obscured);
}

enum { MOUSE_JUMP = 300 };
static _Atomic unsigned mouse_put, mouse_left, mouse_detached, mouse_reads[S32_MOUSE_WAYS], mouse_jumps[S32_MOUSE_WAYS], mouse_elsewhere;
static _Atomic double mouse_put_x, mouse_put_y;

void s32_mouse_read(int way, double x, double y)
{
    if (!mouse_put && !mouse_detached) return;
    if (way == S32_MOUSE_PLACE) {
        if (!mouse_put) return;
        x -= mouse_put_x;
        y -= mouse_put_y;
        if (!pthread_main_np()) ++mouse_elsewhere;
    }
    ++mouse_reads[way];
    if (fabs(x) > MOUSE_JUMP || fabs(y) > MOUSE_JUMP) ++mouse_jumps[way];
}

static _Atomic int pointer_detached;
static int detach_hid_cursor;
static int came_back;

/* Whoever comes back to a program by a click on its title bar is about to move the window, so the pointer is left alone there. */
static int on_title_bar(void)
{
    static int found;
    if (!came_back) return 0;
    if (found && [NSEvent pressedMouseButtons]) return 1;
    NSPoint at = [NSEvent mouseLocation];
    came_back = 0;
    for (NSWindow *w in [NSApp orderedWindows]) {
        if (![w isVisible] || !NSPointInRect(at, [w frame])) continue;
        came_back = ([w styleMask] & NSWindowStyleMaskTitled) && !([w styleMask] & NSWindowStyleMaskFullScreen) &&
                    !NSPointInRect(at, [w contentRectForFrameRect:[w frame]]);
        break;
    }
    return found = came_back;
}

static void apply_association(void)
{
    static int looks_again;
    int detach = pointer_detached && [NSApp isActive];
    if (detach && on_title_bar()) {
        detach = 0;
        if (!looks_again++) {
            s32_main_turn_after(0.1, ^{
                looks_again = 0;
                apply_association();
            });
        }
    }
    CGAssociateMouseAndMouseCursorPosition(!detach);
    if (detach != detach_hid_cursor) {
        hide_on_display(detach);
        detach_hid_cursor = detach;
    }
}

static void reattach_at_exit(void)
{
    if (pointer_detached) CGAssociateMouseAndMouseCursorPosition(true);
    if (detach_hid_cursor) CGDisplayShowCursor(kCGDirectMainDisplay);
}

BRIDGE(b_CGAssociateMouseAndMouseCursorPosition)
{
    pointer_detached = !A(c, 0);
    if (pointer_detached) ++mouse_detached;
    if (!s32_headless()) {
        static dispatch_once_t once;
        dispatch_once(&once, ^{
            s32_at_exit(reattach_at_exit);
            s32_main_turn(^{
                NSNotificationCenter *center = [NSNotificationCenter defaultCenter];
                [center addObserverForName:NSApplicationWillBecomeActiveNotification object:nil queue:nil
                                usingBlock:^(NSNotification *n) { came_back = 1; }];
                for (NSString *name in @[NSApplicationDidBecomeActiveNotification, NSApplicationDidResignActiveNotification])
                    [center addObserverForName:name object:nil queue:nil usingBlock:^(NSNotification *n) { apply_association(); }];
            });
        });
        s32_debug("display: pointer %s", pointer_detached ? "detached from mouse motion while active" : "follows the mouse");
        s32_main_turn(^{ apply_association(); });
    }
    R32(c, kCGErrorSuccess);
}

static _Atomic int warps_without_pause;

void s32_mouse_describe(char *out, size_t size)
{
    static const char *const ways[] = {"places", "deltas of events", "last deltas", "devices"};
    out[0] = 0;
    if (mouse_put + mouse_detached < 20) return;
    int n = snprintf(out, size, "mouse: put back x%u (%u left out), detached x%u, the pause after it %s; read", mouse_put, mouse_left, mouse_detached,
                     warps_without_pause ? "off" : "on");
    int found = 0;
    for (int k = 0; k < S32_MOUSE_WAYS && n < (int)size; ++k)
        if (mouse_reads[k]) n += snprintf(out + n, size - (size_t)n, "%s %s x%u (%u far)", found++ ? "," : "", ways[k], mouse_reads[k], mouse_jumps[k]);
    if (!found && n < (int)size) n += snprintf(out + n, size - (size_t)n, " in no known way");
    if (mouse_elsewhere && n < (int)size) snprintf(out + n, size - (size_t)n, ", x%u on another thread", mouse_elsewhere);
}

/* macOS ignores the mouse for a quarter of a second after a warp. A game that puts the pointer back for every picture turns
   that off first, or its mouse look stands still. */

BRIDGE(b_CGSetLocalEventsSuppressionInterval)
{
    double seconds = AD(c, 0);
    warps_without_pause = seconds <= 0;
    if (s32_headless()) {
        R32(c, kCGErrorSuccess);
        return;
    }
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
    R32(c, (uint32_t)CGSetLocalEventsSuppressionInterval(seconds));
#pragma clang diagnostic pop
}

static void warp_now(CGPoint to)
{
    if ([NSApp isActive] && !on_title_bar()) {
        double h, v;
        s32_display_to_guest(to.x, to.y, &h, &v);
        s32_hid_warp(h, v, to.x, to.y, ^{ CGWarpMouseCursorPosition(to); });
        if (warps_without_pause && !pointer_detached) CGAssociateMouseAndMouseCursorPosition(true);
    } else {
        ++mouse_left;
    }
    carbon_live_mouse_moved();
}

static CGPoint corner;
static int corner_waits;

/* When one of Feral's games comes to the front it puts the pointer in the top left corner and back in one go. The menu bar of a
   full screen window opens there, and with the mouse detached nothing closes it, so the corner waits for the next move. */
void s32_settle_pointer(void)
{
    if (!corner_waits || !pthread_main_np()) return;
    corner_waits = 0;
    warp_now(corner);
}

static void warp(double x, double y)
{
    struct mode m;
    s32_display_room(&m.width, &m.height);
    x = fmin(fmax(x, 0), m.width - 1.0);
    y = fmin(fmax(y, 0), m.height - 1.0);
    mouse_put_x = x;
    mouse_put_y = y;
    ++mouse_put;
    if (s32_headless() || s32_input_scripted()) {
        s32_hid_warp(x, y, x, y, ^{
            s32_input_hold_point(x, y);
            s32_input_warp(x, y);
        });
        return;
    }
    double hx, hy;
    s32_display_to_host(x, y, &hx, &hy);
    int waits = !x && !y && pthread_main_np();
    run_on_main(^{
        corner_waits = waits;
        if (!waits) {
            warp_now(CGPointMake(hx, hy));
            return;
        }
        corner = CGPointMake(hx, hy);
        CFRunLoopPerformBlock(CFRunLoopGetMain(), kCFRunLoopCommonModes, ^{ s32_settle_pointer(); });
        CFRunLoopWakeUp(CFRunLoopGetMain());
    });
}

BRIDGE(b_CGWarpMouseCursorPosition)
{
    warp(AF(c, 0), AF(c, 1));
    R32(c, kCGErrorSuccess);
}

BRIDGE(b_CGDisplayMoveCursorToPoint)
{
    if (!s32_is_display(A(c, 0))) {
        R32(c, kCGErrorIllegalArgument);
        return;
    }
    warp(AF(c, 1), AF(c, 2));
    R32(c, kCGErrorSuccess);
}

BRIDGE(b_CGGetLastMouseDelta)
{
    int32_t dx = 0, dy = 0;
    if (!s32_headless() && !s32_input_scripted()) CGGetLastMouseDelta(&dx, &dy);
    else s32_input_script_take_delta(&dx, &dy);
    s32_mouse_read(S32_MOUSE_LAST_DELTA, dx, dy);
    if (A(c, 0)) gw32(A(c, 0), (uint32_t)dx);
    if (A(c, 1)) gw32(A(c, 1), (uint32_t)dy);
}

/* The newer call for the same pause. A source that only the program has is no matter of the mouse. */
BRIDGE(b_CGEventSourceSetLocalEventsSuppressionInterval)
{
    CFTypeRef source = s32_cf_from_guest(A(c, 0));
    double seconds = AD(c, 1);
    if (!source || CFGetTypeID(source) != CGEventSourceGetTypeID()) return;
    CGEventSourceSetLocalEventsSuppressionInterval((CGEventSourceRef)source, seconds);
    CGEventSourceStateID state = CGEventSourceGetSourceStateID((CGEventSourceRef)source);
    if (state == kCGEventSourceStateCombinedSessionState || state == kCGEventSourceStateHIDSystemState) warps_without_pause = seconds <= 0;
}

BRIDGE(b_CGEventSourceSecondsSinceLastEventType)
{
    RD(c, CGEventSourceSecondsSinceLastEventType((CGEventSourceStateID)A(c, 0), (CGEventType)A(c, 1)));
}

enum { GAMMA_SIZE = 256 };
static float gamma_table[3][GAMMA_SIZE];
static int gamma_ready, gamma_by_table;
static float gamma_formula[9];

static void set_gamma_formula(const float *f)
{
    memcpy(gamma_formula, f, sizeof(gamma_formula));
    for (int channel = 0; channel < 3; ++channel)
        for (int k = 0; k < GAMMA_SIZE; ++k)
            gamma_table[channel][k] =
                f[3 * channel] + (f[3 * channel + 1] - f[3 * channel]) * powf(k / (float)(GAMMA_SIZE - 1), f[3 * channel + 2]);
    gamma_ready = 1;
    gamma_by_table = 0;
}

static void reset_gamma(void) { set_gamma_formula((const float[9]){0, 1, 1, 0, 1, 1, 0, 1, 1}); }

BRIDGE(b_CGGetDisplayTransferByTable)
{
    uint32_t capacity = A(c, 1);
    if (!s32_is_display(A(c, 0)) || !capacity || !A(c, 2) || !A(c, 3) || !A(c, 4)) {
        R32(c, kCGErrorIllegalArgument);
        return;
    }
    if (!gamma_ready) reset_gamma();
    uint32_t n = capacity < GAMMA_SIZE ? capacity : GAMMA_SIZE;
    for (int channel = 0; channel < 3; ++channel) memcpy(g2h(A(c, 2 + channel)), gamma_table[channel], n * 4);
    if (A(c, 5)) gw32(A(c, 5), n);
    R32(c, kCGErrorSuccess);
}

BRIDGE(b_CGSetDisplayTransferByTable)
{
    uint32_t size = A(c, 1);
    if (!s32_is_display(A(c, 0)) || !size || !A(c, 2) || !A(c, 3) || !A(c, 4)) {
        R32(c, kCGErrorIllegalArgument);
        return;
    }
    for (int channel = 0; channel < 3; ++channel) {
        const uint8_t *in = g2h(A(c, 2 + channel));
        for (int k = 0; k < GAMMA_SIZE; ++k) {
            double at = (double)k * (size - 1) / (GAMMA_SIZE - 1);
            uint32_t low = (uint32_t)at, high = low + 1 < size ? low + 1 : low;
            float a, b;
            memcpy(&a, in + 4 * (size_t)low, 4);
            memcpy(&b, in + 4 * (size_t)high, 4);
            gamma_table[channel][k] = (float)(a + (b - a) * (at - low));
        }
    }
    gamma_ready = gamma_by_table = 1;
    R32(c, kCGErrorSuccess);
}

BRIDGE(b_CGGetDisplayTransferByFormula)
{
    int ok = s32_is_display(A(c, 0));
    for (int k = 0; k < 9; ++k) ok = ok && A(c, 1 + k);
    if (!ok) {
        R32(c, kCGErrorIllegalArgument);
        return;
    }
    if (!gamma_ready) reset_gamma();
    static const float unknown[3] = {0, 1, 1 / 1.4f};
    for (int k = 0; k < 9; ++k) memcpy(g2h(A(c, 1 + k)), gamma_by_table ? &unknown[k % 3] : &gamma_formula[k], 4);
    R32(c, gamma_by_table ? kCGErrorNoneAvailable : kCGErrorSuccess);
}

BRIDGE(b_CGSetDisplayTransferByFormula)
{
    if (!s32_is_display(A(c, 0))) {
        R32(c, kCGErrorIllegalArgument);
        return;
    }
    float f[9];
    for (int k = 0; k < 9; ++k) f[k] = AF(c, 1 + k);
    for (int k = 0; k < 9; k += 3) {
        if (f[k] >= 0 && f[k] <= f[k + 1] && f[k + 1] <= 1 && f[k + 2] > 0) continue;
        R32(c, kCGErrorRangeCheck);
        return;
    }
    set_gamma_formula(f);
    R32(c, kCGErrorSuccess);
}

BRIDGE(b_CGDisplayRestoreColorSyncSettings) { reset_gamma(); }
BRIDGE(b_CGDisplayGammaTableCapacity) { R32(c, s32_is_display(A(c, 0)) ? GAMMA_SIZE : 0); }

BRIDGE(b_CGDisplayRegisterReconfigurationCallback)
{
    pthread_mutex_lock(&lock);
    if (A(c, 0) && reconfiguration_count < 32) {
        reconfiguration[reconfiguration_count].callback = A(c, 0);
        reconfiguration[reconfiguration_count++].user = A(c, 1);
    }
    pthread_mutex_unlock(&lock);
    R32(c, A(c, 0) ? kCGErrorSuccess : kCGErrorIllegalArgument);
}

BRIDGE(b_CGDisplayRemoveReconfigurationCallback)
{
    pthread_mutex_lock(&lock);
    for (int k = 0; k < reconfiguration_count; ++k) {
        if (reconfiguration[k].callback != A(c, 0) || reconfiguration[k].user != A(c, 1)) continue;
        --reconfiguration_count;
        memmove(reconfiguration + k, reconfiguration + k + 1, (size_t)(reconfiguration_count - k) * sizeof(*reconfiguration));
        break;
    }
    pthread_mutex_unlock(&lock);
    R32(c, A(c, 0) ? kCGErrorSuccess : kCGErrorIllegalArgument);
}

/* Fades are not shown: a fade that the program waits for is over at once. */
static uint32_t fade_token;
static double fade_reserved_until, fade_running_until;

static int fade_running(void) { return CFAbsoluteTimeGetCurrent() < fade_running_until; }

static int fade_reserved(uint32_t token)
{
    return token && token == fade_token && CFAbsoluteTimeGetCurrent() < fade_reserved_until;
}

BRIDGE(b_CGAcquireDisplayFadeReservation)
{
    float seconds = AF(c, 0);
    if (!A(c, 1) || !(seconds > 0)) {
        R32(c, kCGErrorIllegalArgument);
        return;
    }
    if (fade_reserved(fade_token) || fade_running()) {
        gw32(A(c, 1), 0);
        R32(c, kCGErrorNoneAvailable);
        return;
    }
    static uint32_t last;
    fade_token = ++last;
    fade_reserved_until = CFAbsoluteTimeGetCurrent() + fmin(seconds, kCGMaxDisplayReservationInterval);
    gw32(A(c, 1), fade_token);
    R32(c, kCGErrorSuccess);
}

BRIDGE(b_CGReleaseDisplayFadeReservation)
{
    int held = fade_reserved(A(c, 0));
    if (held) fade_token = 0;
    R32(c, held ? kCGErrorSuccess : kCGErrorIllegalArgument);
}

BRIDGE(b_CGDisplayFade)
{
    if (!fade_reserved(A(c, 0))) {
        R32(c, kCGErrorIllegalArgument);
        return;
    }
    if (fade_running()) {
        R32(c, kCGErrorNoneAvailable);
        return;
    }
    if (!A(c, 7)) fade_running_until = CFAbsoluteTimeGetCurrent() + fmin(AF(c, 1), kCGMaxDisplayReservationInterval);
    R32(c, kCGErrorSuccess);
}

BRIDGE(b_CGDisplayFadeOperationInProgress) { R32(c, fade_reserved(fade_token) || fade_running()); }

BRIDGE(b_CGDisplayVendorNumber)
{
    R32(c, s32_is_display(A(c, 0)) ? CGDisplayVendorNumber(s32_main_display_id()) : UINT32_MAX);
}

BRIDGE(b_CGDisplayModelNumber)
{
    R32(c, s32_is_display(A(c, 0)) ? CGDisplayModelNumber(s32_main_display_id()) : UINT32_MAX);
}

BRIDGE(b_CGDisplayScreenSize)
{
    CGSize size = s32_is_display(A(c, 0)) ? CGDisplayScreenSize(CGMainDisplayID()) : CGSizeZero;
    float w = (float)size.width, h = (float)size.height;
    uint32_t a, b;
    memcpy(&a, &w, 4);
    memcpy(&b, &h, 4);
    R64(c, (uint64_t)b << 32 | a);
}

BRIDGE(b_CGDisplayRotation) { RD(c, 0.0); }

BRIDGE(b_IODisplayCreateInfoDictionary)
{
    CFMutableDictionaryRef dict = CFDictionaryCreateMutable(NULL, 0, &kCFTypeDictionaryKeyCallBacks,
                                                            &kCFTypeDictionaryValueCallBacks);
    put_int(dict, CFSTR("DisplayVendorID"), 0);
    put_int(dict, CFSTR("DisplayProductID"), 0);
    put_int(dict, CFSTR("DisplaySerialNumber"), 0);
    if (!(A(c, 1) & 0x400)) {
        @autoreleasepool {
            NSString *name = [[[NSScreen screens] firstObject] localizedName];
            if (![name length]) name = @"Display";
            CFDictionarySetValue(dict, CFSTR("DisplayProductName"), (CFDictionaryRef) @{@"en_US" : name});
        }
    }
    RGIVE(c, dict);
}

BRIDGE(b_CGDisplayIOServicePort) { R32(c, s32_is_display(A(c, 0)) ? iokit_display_service(A(c, 0)) : 0); }

static const struct bridge_def cgdisplay_defs[] = {
    BFN("_CGMainDisplayID", b_CGMainDisplayID),
    BFN("_CGGetActiveDisplayList", b_CGGetActiveDisplayList),
    BFN("_CGGetOnlineDisplayList", b_CGGetActiveDisplayList),
    BFN("_CGGetDisplaysWithRect", b_CGGetDisplaysWithRect),
    BFN("_CGGetDisplaysWithPoint", b_CGGetDisplaysWithPoint),
    BFN("_CGGetDisplaysWithOpenGLDisplayMask", b_CGGetDisplaysWithOpenGLDisplayMask),
    BFN("_CGDisplayBounds", b_CGDisplayBounds),
    BFN("_CGDisplayPixelsWide", b_CGDisplayPixelsWide),
    BFN("_CGDisplayPixelsHigh", b_CGDisplayPixelsHigh),
    BFN("_CGDisplayBitsPerPixel", b_CGDisplayBitsPerPixel),
    BFN("_CGDisplayBitsPerSample", b_CGDisplayBitsPerSample),
    BFN("_CGDisplaySamplesPerPixel", b_CGDisplaySamplesPerPixel),
    BFN("_CGDisplayBytesPerRow", b_CGDisplayBytesPerRow),
    BFN("_CGDisplayCurrentMode", b_CGDisplayCurrentMode),
    BFN("_CGDisplayAvailableModes", b_CGDisplayAvailableModes),
    BFN("_CGDisplayBestModeForParameters", b_CGDisplayBestModeForParameters),
    BFN("_CGDisplayBestModeForParametersAndRefreshRate", b_CGDisplayBestModeForParametersAndRefreshRate),
    BFN("_CGDisplaySwitchToMode", b_CGDisplaySwitchToMode),
    BFN("_CGDisplayCapture", b_CGDisplayCapture),
    BFN("_CGDisplayCaptureWithOptions", b_CGDisplayCapture),
    BFN("_CGCaptureAllDisplays", b_CGCaptureAllDisplays),
    BFN("_CGCaptureAllDisplaysWithOptions", b_CGCaptureAllDisplays),
    BFN("_CGDisplayRelease", b_CGDisplayRelease),
    BFN("_CGReleaseAllDisplays", b_CGReleaseAllDisplays),
    BFN("_CGDisplayIsCaptured", b_CGDisplayIsCaptured),
    BFN("_CGShieldingWindowLevel", b_CGShieldingWindowLevel),
    BFN("_CGShieldingWindowID", b_CGShieldingWindowID),
    BFN("_CGWindowLevelForKey", b_CGWindowLevelForKey),
    BFN("_CGDisplayIDToOpenGLDisplayMask", b_CGDisplayIDToOpenGLDisplayMask),
    BFN("_CGOpenGLDisplayMaskToDisplayID", b_CGOpenGLDisplayMaskToDisplayID),
    BFN("_CGDisplayIsMain", b_is_display),
    BFN("_CGDisplayIsActive", b_is_display),
    BFN("_CGDisplayIsOnline", b_is_display),
    BFN("_CGDisplayIsAsleep", b_zero),
    BFN("_CGDisplayIsBuiltin", b_is_display),
    BFN("_CGDisplayIsInMirrorSet", b_zero),
    BFN("_CGDisplayIsAlwaysInMirrorSet", b_zero),
    BFN("_CGDisplayIsInHWMirrorSet", b_zero),
    BFN("_CGDisplayMirrorsDisplay", b_CGDisplayMirrorsDisplay),
    BFN("_CGDisplayPrimaryDisplay", b_CGDisplayPrimaryDisplay),
    BFN("_CGDisplayUnitNumber", b_zero),
    BFN("_CGDisplayVendorNumber", b_CGDisplayVendorNumber),
    BFN("_CGDisplayModelNumber", b_CGDisplayModelNumber),
    BFN("_CGDisplaySerialNumber", b_zero),
    BFN("_CGDisplayIOServicePort", b_CGDisplayIOServicePort),
    BFN("_CGDisplayBaseAddress", b_CGDisplayBaseAddress),
    BFN("_CGDisplayAddressForPosition", b_CGDisplayAddressForPosition),
    BFN("_CGDisplayBeamPosition", b_CGDisplayBeamPosition),
    BFN("_CGDisplayWaitForBeamPositionOutsideLines", b_CGDisplayWaitForBeamPositionOutsideLines),
    BFN("_CGDisplayCanSetPalette", b_zero),
    BFN("_CGDisplaySetPalette", b_none_available),
    BFN("_CGDisplayHideCursor", b_CGDisplayHideCursor),
    BFN("_CGDisplayShowCursor", b_CGDisplayShowCursor),
    BFN("_CGCursorIsVisible", b_CGCursorIsVisible),
    BFN("_CGCursorIsDrawnInFramebuffer", b_zero),
    BFN("_CGAssociateMouseAndMouseCursorPosition", b_CGAssociateMouseAndMouseCursorPosition),
    BFN("_CGWarpMouseCursorPosition", b_CGWarpMouseCursorPosition),
    BFN("_CGDisplayMoveCursorToPoint", b_CGDisplayMoveCursorToPoint),
    BFN("_CGGetLastMouseDelta", b_CGGetLastMouseDelta),
    BFN("_CGSetLocalEventsSuppressionInterval", b_CGSetLocalEventsSuppressionInterval),
    BFN("_CGEventSourceSetLocalEventsSuppressionInterval", b_CGEventSourceSetLocalEventsSuppressionInterval),
    BFN("_CGSetLocalEventsFilterDuringSuppressionState", b_zero),
    BFN("_CGSetLocalEventsFilterDuringSupressionState", b_zero),
    BFN("_CGEnableEventStateCombining", b_zero),
    BFN("_CGEventSourceSecondsSinceLastEventType", b_CGEventSourceSecondsSinceLastEventType),
    BFN("_CGGetDisplayTransferByTable", b_CGGetDisplayTransferByTable),
    BFN("_CGSetDisplayTransferByTable", b_CGSetDisplayTransferByTable),
    BFN("_CGGetDisplayTransferByFormula", b_CGGetDisplayTransferByFormula),
    BFN("_CGSetDisplayTransferByFormula", b_CGSetDisplayTransferByFormula),
    BFN("_CGDisplayRestoreColorSyncSettings", b_CGDisplayRestoreColorSyncSettings),
    BFN("_CGDisplayGammaTableCapacity", b_CGDisplayGammaTableCapacity),
    BFN("_CGDisplayRegisterReconfigurationCallback", b_CGDisplayRegisterReconfigurationCallback),
    BFN("_CGDisplayRemoveReconfigurationCallback", b_CGDisplayRemoveReconfigurationCallback),
    BFN("_CGAcquireDisplayFadeReservation", b_CGAcquireDisplayFadeReservation),
    BFN("_CGReleaseDisplayFadeReservation", b_CGReleaseDisplayFadeReservation),
    BFN("_CGDisplayFade", b_CGDisplayFade),
    BFN("_CGDisplayFadeOperationInProgress", b_CGDisplayFadeOperationInProgress),
    BFN("_CGDisplayScreenSize", b_CGDisplayScreenSize),
    BFN("_CGDisplayRotation", b_CGDisplayRotation),
    BFN("_IODisplayCreateInfoDictionary", b_IODisplayCreateInfoDictionary),
};

void bridge_cgdisplay_register(void)
{
    bridge_register(cgdisplay_defs, sizeof(cgdisplay_defs) / sizeof(cgdisplay_defs[0]));
}
