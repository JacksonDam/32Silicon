/* The handles programs use for the host's objects and memory: what one names stays right when memory is used again. */
#import <Foundation/Foundation.h>
#import <objc/runtime.h>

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

    int many[64];
    uint32_t dropped = handle_for_opaque(many);
    handle_drop(dropped);
    handle_drop(dropped);
    check("a handle dropped twice is given out once", handle_for_opaque(many + 1) != handle_for_opaque(many + 2));
    return failed != 0;
}
