// link: -fno-objc-arc -framework Foundation
// expected: file
// Code that reads the class from an object's address gets it for tagged pointers of arm64 as well. A class with the mark of
// old Swift libraries keeps it.
#import <Foundation/Foundation.h>
#import <objc/runtime.h>
#include <dlfcn.h>

struct ro { uint32_t flags, start, size, reserved; const uint8_t *layout; const char *name; void *methods, *protocols, *ivars; const uint8_t *weak; void *properties; };
struct class { struct class *meta, *super; void *cache; uint64_t mask, data; uint32_t swift[8]; void *more[8]; };

static struct ro meta_ro = {1, 40, 40, 0, NULL, "Marked"}, class_ro = {0, 8, 8, 0, NULL, "Marked"};
static struct class meta, class;

int main(void)
{
    @autoreleasepool {
        id objects[] = {@7, [NSString stringWithFormat:@"%d", 12], [NSDate dateWithTimeIntervalSinceReferenceDate:5], [NSNumber numberWithDouble:0.5], [[NSObject new] autorelease]};
        uint64_t mask = 0x7ffffffffff8;
        for (int k = 0; k < 5; ++k) {
            uint64_t moved, masked = mask;
            uint8_t same;
            void *right = object_getClass(objects[k]);
            __asm__ volatile("movq (%1), %0" : "=r"(moved) : "r"(objects[k]));
            __asm__ volatile("andq (%1), %0" : "+r"(masked) : "r"(objects[k]));
            uint64_t over = (uint64_t)objects[k];
            __asm__ volatile("movq (%0), %0" : "+r"(over));
            __asm__ volatile("cmpq (%1), %2; sete %0" : "=q"(same) : "r"(objects[k]), "r"(moved));
            printf("%d: %d %d %d %d\n", k, (void *)(moved & mask) == right, (void *)masked == right, (void *)(over & mask) == right, same);
        }
        Class (*read_pair)(Class, const void *) = dlsym(RTLD_DEFAULT, "objc_readClassPair");
        void *empty = dlsym(RTLD_DEFAULT, "_objc_empty_cache");
        uint32_t info[2] = {0, 5 << 8};
        meta = (struct class){(void *)object_getClass([NSObject class]), (void *)object_getClass([NSObject class]), empty, 0, (uint64_t)&meta_ro | 1};
        class = (struct class){&meta, (void *)[NSObject class], empty, 0, (uint64_t)&class_ro | 1};
        Class made = read_pair((Class)&class, info);
        id object = [[made new] autorelease];
        printf("%s, marks %d %d\n", object_getClassName(object), (int)(class.data & 3), (int)(meta.data & 3));
    }
    return 0;
}
