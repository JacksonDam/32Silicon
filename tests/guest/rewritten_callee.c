#include <CoreFoundation/CoreFoundation.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>

/* A function is rewritten and called through a pointer first, then by an old caller at the start of a callback, which
   goes on to code that never ran before. */
typedef int function(void);

enum { FAR = 1 << 26 };
static uint8_t *code;
static function *old_caller, *fresh;
static int got[3];

static function *place(uint8_t op, uint32_t operand)
{
    uint8_t *at = code;
    at[0] = op;
    memcpy(at + 1, &operand, 4);
    at[5] = 0xc3;
    code += 64;
    return (function *)(void *)at;
}

static function *returning(uint32_t value) { return place(0xb8, value); }
static function *calling(function *callee) { return place(0xe8, (uint32_t)callee - (uint32_t)code - 5); }

static void called(const void *value, void *context)
{
    got[0] = old_caller();
    got[1] = fresh();
    got[2] = old_caller();
}

int main(void)
{
    code = mmap(NULL, FAR + 0x10000, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANON, -1, 0);
    function *volatile rewritten = returning(0);
    uint8_t *near = code;
    code = (uint8_t *)(void *)rewritten + FAR;
    function *volatile other = returning(7); /* shares the cache entry of rewritten */
    code = near;
    old_caller = calling(rewritten);
    fresh = returning(1);
    const void *one = "";
    CFArrayRef array = CFArrayCreate(NULL, &one, 1, NULL);
    for (int k = 0; k < 20; ++k) CFArrayApplyFunction(array, CFRangeMake(0, 1), called, NULL);
    int wrong = 0;
    for (int k = 1; k <= 20; ++k) {
        uint32_t value = 100 + k;
        memcpy((uint8_t *)(void *)rewritten + 1, &value, 4);
        other();
        int first = rewritten();
        fresh = returning(1000 + k);
        CFArrayApplyFunction(array, CFRangeMake(0, 1), called, NULL);
        if (first == 100 + k && got[0] == 100 + k && got[1] == 1000 + k && got[2] == 100 + k) continue;
        if (!wrong++) printf("round %d: %d, then %d %d %d\n", k, first, got[0], got[1], got[2]);
    }
    printf("%d of 20 wrong\n", wrong);
    return 0;
}
