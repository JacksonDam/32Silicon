/* What Steam's overlay does with the layers of a program, as seen from outside: when no picture has been shown for a while it
   remembers the layer that the next one is for, without keeping it, and with every picture from then on, of whatever layer, it
   asks that one whether it wants extended range. Here a layer that is gone by then ends the program, always. */
#include <dlfcn.h>
#include <objc/message.h>
#include <objc/runtime.h>
#include <pthread.h>
#include <time.h>
#include <unistd.h>

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static id remembered;
static int gone;
static uint64_t last;
static id (*next_drawable)(id, SEL);
static void (*dealloc)(id, SEL);

static id my_next_drawable(id layer, SEL selector)
{
    uint64_t now = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    pthread_mutex_lock(&lock);
    if (!last || now - last > 1000000000) {
        remembered = layer;
        gone = 0;
    }
    last = now;
    if (gone) {
        static const char text[] = "overlay: the layer it remembers is gone\n";
        write(STDOUT_FILENO, text, sizeof(text) - 1);
        _exit(1);
    }
    if (remembered) ((BOOL (*)(id, SEL))objc_msgSend)(remembered, sel_registerName("wantsExtendedDynamicRangeContent"));
    pthread_mutex_unlock(&lock);
    return next_drawable(layer, selector);
}

static void my_dealloc(id layer, SEL selector)
{
    pthread_mutex_lock(&lock);
    if (layer == remembered) gone = 1;
    pthread_mutex_unlock(&lock);
    dealloc(layer, selector);
}

__attribute__((constructor)) static void begin(void)
{
    dlopen("/System/Library/Frameworks/QuartzCore.framework/QuartzCore", RTLD_LAZY);
    Class layer = (Class)objc_getClass("CAMetalLayer");
    if (!layer) return;
    Method next = class_getInstanceMethod(layer, sel_registerName("nextDrawable")), end = class_getInstanceMethod(layer, sel_registerName("dealloc"));
    next_drawable = (id (*)(id, SEL))method_getImplementation(next);
    dealloc = (void (*)(id, SEL))method_getImplementation(end);
    class_replaceMethod(layer, sel_registerName("nextDrawable"), (IMP)my_next_drawable, method_getTypeEncoding(next));
    class_replaceMethod(layer, sel_registerName("dealloc"), (IMP)my_dealloc, method_getTypeEncoding(end));
}
