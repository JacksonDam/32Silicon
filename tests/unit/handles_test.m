/* The handles programs use for the host's objects and memory: what one names stays right when memory is used again. */
#import <Foundation/Foundation.h>
#import <objc/runtime.h>

#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <sys/mman.h>

#include "../../src/bridge/handles.h"
#include "../../src/gmem.h"
#include "../../src/log.h"

uint8_t *gmem_base, *gmem_low;

uint32_t gmem_map(uint32_t address, uint32_t size, int prot, int fixed)
{
    (void)size, (void)prot, (void)fixed;
    return address;
}

void s32_fork_lock(pthread_mutex_t *lock, int order)
{
    (void)lock, (void)order;
}

void s32_fatal(const char *format, ...)
{
    va_list args;
    va_start(args, format);
    vfprintf(stderr, format, args);
    va_end(args);
    exit(1);
}

static uint32_t isa_of(const void *host, uint32_t *size)
{
    (void)host;
    *size = 16;
    return 0x1000;
}

static int failed;

static void check(const char *what, int ok)
{
    printf("%s: %s\n", ok ? "ok" : "FAILED", what);
    failed += !ok;
}

int main(void)
{
    uint8_t *memory = mmap(NULL, HANDLE_SIZE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    gmem_base = gmem_low = memory - HANDLE_BASE;
    handles_init();
    handle_set_isa_provider(isa_of);

    uint64_t *block = calloc(8, sizeof(*block));
    object_setClass((id)block, [NSObject class]);
    uint32_t object = handle_for(block);
    check("an object", object && !handle_is_opaque(object) && handle_for(block) == object);
    check("the same object asked for as memory", handle_for_opaque(block) == object && !handle_is_opaque(object));

    block[0] = 0x153335643;
    uint32_t opaque = handle_for_opaque(block);
    check("memory where an object was", opaque != object && handle_is_opaque(opaque) && handle_host(opaque) == block);
    check("that memory again", handle_for_opaque(block) == opaque);
    block[0] = 0;
    check("that memory with other contents", handle_for_opaque(block) == opaque);
    object_setClass((id)block, [NSObject class]);
    uint32_t next = handle_for(block);
    check("an object where memory was", next != opaque && !handle_is_opaque(next));
    memset(block, 0, 64);
    check("cleared memory where an object was", handle_is_opaque(handle_for_opaque(block)));

    uint64_t *other = calloc(8, sizeof(*other)), *isa = malloc(8 * sizeof(*isa));
    memset(isa, 0xa5, 8 * sizeof(*isa));
    const uint64_t contents[] = {(uintptr_t)other, (uintptr_t)isa, (uintptr_t)main, (uintptr_t)&failed, (uintptr_t)isa | 1ull << 60, (uintptr_t)main | 0x5a3ull << 47,
                                 0x100000007, 0x16b2f0a40, ~0ull, 0x8000000000000001, 0x7ffffffffff8, 0x4242424242424242};
    int right = 1;
    for (size_t k = 0; k < sizeof(contents) / sizeof(contents[0]); ++k) {
        uint64_t *place = calloc(8, sizeof(*place));
        object_setClass((id)place, [NSObject class]);
        handle_for(place);
        place[0] = contents[k];
        right &= handle_is_opaque(handle_for_opaque(place));
    }
    check("memory with anything in it where an object was", right);

    NSMutableString *watched = [[NSMutableString alloc] init];
    NSObject *plain = [[NSObject alloc] init];
    uint32_t kept = handle_for(plain);
    Class below = objc_allocateClassPair([NSObject class], "Below", 0);
    objc_registerClassPair(below);
    object_setClass(plain, below);
    check("an object that changed to a subclass", handle_for_opaque(plain) == kept);
    uint32_t text = handle_for(watched);
    check("another class of object", handle_for_opaque(watched) == text);

    int many[64];
    uint32_t dropped = handle_for_opaque(many);
    handle_drop(dropped);
    handle_drop(dropped);
    check("a handle dropped twice is given out once", handle_for_opaque(many + 1) != handle_for_opaque(many + 2));
    return failed != 0;
}
