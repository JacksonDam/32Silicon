#import <Foundation/Foundation.h>
#import <objc/runtime.h>

#include "call.h"
#include "cpu.h"
#include "load.h"
#include "objc.h"
#include "../log.h"

#include <string.h>
#include <sys/mman.h>

/* Programs up to 2019 bring the libraries of Swift. Those stop from macOS 10.14.4 on, which has its own, and know Intel's
   tagged pointers only. */

@interface X64ProcessInfoBeforeSwift : NSProcessInfo
@end
@implementation X64ProcessInfoBeforeSwift
+ (NSProcessInfo *)processInfo
{
    static id one;
    static dispatch_once_t once;
    dispatch_once(&once, ^{ one = [[self alloc] init]; });
    return one;
}
- (NSOperatingSystemVersion)operatingSystemVersion { return (NSOperatingSystemVersion){10, 14, 3}; }
- (BOOL)isOperatingSystemAtLeastVersion:(NSOperatingSystemVersion)v
{
    return v.majorVersion < 10 || (v.majorVersion == 10 && (v.minorVersion < 14 || (v.minorVersion == 14 && v.patchVersion <= 3)));
}
@end

/* It keeps the address of a string together with marks in the highest bits. */
static CFStringRef copy_string(CFAllocatorRef allocator, CFStringRef string)
{
    CFStringRef copy = CFStringCreateCopy(allocator, string);
    if ((intptr_t)copy > 0) return copy;
    CFStringRef plain = CFStringCreateMutableCopy(allocator, 0, copy);
    CFRelease(copy);
    return plain;
}

uint64_t x64_swift_symbol(const char *path, const char *name)
{
    if (strcmp(strrchr(path, '/') + 1, "libswiftCore.dylib")) return 0;
    if (!strcmp(name, "_OBJC_CLASS_$_NSProcessInfo")) return (uint64_t)[X64ProcessInfoBeforeSwift class];
    return strcmp(name, "_CFStringCreateCopy") ? 0 : (uint64_t)copy_string;
}

/* It takes a string that is a tagged pointer for one of Intel's, which are short, when the lowest bit is set. So the
   function that takes over strings gets others: its beginning goes here, and rest has that beginning and a jump behind it. */
static uint64_t rest;

static int run_bridge(struct x64_cpu *c)
{
    CFStringRef string = (CFStringRef)c->r[X_RDI];
    if ((intptr_t)string < 0) c->r[X_RDI] = (uint64_t)[(id)CFStringCreateMutableCopy(NULL, 0, string) autorelease];
    return x64_go(c, rest);
}

const struct x64_replacement x64_swift_functions[] = {{"x64 takes over a string", run_bridge}, {NULL, NULL}};

static void jump(uint64_t at, uint64_t to)
{
    static const uint8_t code[6] = {0xff, 0x25};
    memcpy((void *)at, code, 6);
    memcpy((void *)(at + 6), &to, 8);
}

/* the same instruction does the same elsewhere */
static int can_move(const struct xinsn *i)
{
    int op = i->op, jumps = (op >= 0x70 && op <= 0x7f) || (op >= 0x180 && op <= 0x18f) || (op >= 0xe0 && op <= 0xe3) || (op >= 0xe8 && op <= 0xeb) || op == 0xc2 || op == 0xc3 || op == 0xff;
    return !jumps && !(i->has_modrm && i->mod == 0 && (i->modrm & 7) == 5);
}

void x64_swift_image(struct x64_image *image)
{
    enum { JUMP = 14, PAGE = 0x4000 };
    if (strcmp(strrchr(image->path, '/') + 1, "libswiftCore.dylib")) return;
    uint64_t function = x64_export(image, "_$ss18_bridgeCocoaStringys01_C4GutsVyXlF"), size = 0;
    struct xinsn i;
    while (function && size < JUMP) {
        if (x64_decode(function + size, &i) && can_move(&i)) size += i.len;
        else function = 0;
    }
    if (!function) {
        s32_warn("%s: strings may come out wrong", image->path);
        return;
    }
    void *memory = mmap(NULL, PAGE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    if (memory == MAP_FAILED) return;
    rest = (uint64_t)memory;
    memcpy(memory, (const void *)function, size);
    jump(rest + size, function + size);
    x64_code(rest, PAGE, X64_CODE);
    jump(function, x64_replaced("x64 takes over a string"));
}

uint64_t x64_tagged_class(uint64_t object)
{
    Class class = object >> 63 ? object_getClass((id)object) : Nil;
    return class && strcmp(class_getName(class), "__NSUnrecognizedTaggedPointer") ? (uint64_t)class : 0;
}
