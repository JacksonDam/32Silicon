/* macOS as the one that puts a program in front, as far as its log tells: a request is turned down while the program has no
   window. Nothing reaches the real one: no window is shown, and the program never gets into the Dock or to the front. */
#include <dlfcn.h>
#include <objc/message.h>
#include <objc/runtime.h>
#include <string.h>
#include <unistd.h>

enum { REGULAR, PROHIBITED = 2 };
static long policy = PROHIBITED;
static int shown, turned_down, asked;

static void say(const char *text) { write(STDOUT_FILENO, text, strlen(text)); }

static void ask(void)
{
    if (policy != REGULAR) return;
    if (!shown) {
        if (!turned_down++) say("macos: a request without a window is turned down\n");
    } else if (!asked++) {
        say("macos: a request with a window\n");
    }
}

static void show(void)
{
    if (!shown++) say("macos: the first window is shown\n");
}

static void activate(id app, SEL selector, BOOL ignoring) { ask(); }
static void activate_plainly(id app, SEL selector) { ask(); }
static BOOL activate_with(id app, SEL selector, unsigned long options) { ask(); return NO; }
static BOOL set_policy(id app, SEL selector, long now) { policy = now; return YES; }
static long get_policy(id app, SEL selector) { return policy; }
static void order(id window, SEL selector, id sender) { show(); }
static void order_regardless(id window, SEL selector) { show(); }
static void order_at(id window, SEL selector, long place, long other) { if (place) show(); }
static BOOL is_visible(id window, SEL selector) { return shown != 0; }
static void nothing(id window, SEL selector) {}

static void replace(const char *class, const char *name, IMP with)
{
    SEL selector = sel_registerName(name);
    Method method = class_getInstanceMethod((Class)objc_getClass(class), selector);
    if (method) class_replaceMethod((Class)objc_getClass(class), selector, with, method_getTypeEncoding(method));
}

__attribute__((constructor)) static void begin(void)
{
    dlopen("/System/Library/Frameworks/AppKit.framework/AppKit", RTLD_LAZY);
    replace("NSApplication", "activateIgnoringOtherApps:", (IMP)activate);
    replace("NSApplication", "activate", (IMP)activate_plainly);
    replace("NSApplication", "setActivationPolicy:", (IMP)set_policy);
    replace("NSApplication", "activationPolicy", (IMP)get_policy);
    replace("NSRunningApplication", "activateWithOptions:", (IMP)activate_with);
    replace("NSWindow", "orderFront:", (IMP)order);
    replace("NSWindow", "makeKeyAndOrderFront:", (IMP)order);
    replace("NSWindow", "orderFrontRegardless", (IMP)order_regardless);
    replace("NSWindow", "orderWindow:relativeTo:", (IMP)order_at);
    replace("NSWindow", "isVisible", (IMP)is_visible);
    replace("NSWindow", "makeKeyWindow", (IMP)nothing);
}
