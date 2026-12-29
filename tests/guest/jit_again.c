// Code that runs until it is translated, then under another rounding, with a fault in its middle, changed, and replaced.
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/ucontext.h>
#include <xmmintrin.h>

struct data { float a, b, product; int add, *from; };

/* int f(struct data *d, int n): n times product = a * b, sum += *from + 5 */
static const uint8_t code[] = {
    0x53,                         /* push ebx */
    0x8b, 0x54, 0x24, 0x08,       /* mov edx, [esp+8] */
    0x8b, 0x4c, 0x24, 0x0c,       /* mov ecx, [esp+12] */
    0x31, 0xc0,                   /* xor eax, eax */
    0xf3, 0x0f, 0x10, 0x02,       /* 11: movss xmm0, [edx] */
    0xf3, 0x0f, 0x59, 0x42, 0x04, /* mulss xmm0, [edx+4] */
    0x8b, 0x5a, 0x10,             /* mov ebx, [edx+16] */
    0xf3, 0x0f, 0x11, 0x42, 0x08, /* movss [edx+8], xmm0 */
    0x83, 0xc0, 0x05,             /* 28: add eax, 5 */
    0x03, 0x03,                   /* 31: add eax, [ebx] */
    0x49,                         /* dec ecx */
    0x75, 0xe7,                   /* jnz 11 */
    0x5b, 0xc3,
};
typedef int (*function)(struct data *, int);

static uint8_t *where;
static int *closed;
static int faults, fault_at, fault_eax, fault_ecx, good = 3;
static struct data d;

static void fault(int number, siginfo_t *info, void *context)
{
    ucontext_t *u = context;
    ++faults;
    fault_at = (int)(u->uc_mcontext->__ss.__eip - (uint32_t)where);
    fault_eax = (int)u->uc_mcontext->__ss.__eax;
    fault_ecx = (int)u->uc_mcontext->__ss.__ecx;
    u->uc_mcontext->__ss.__ebx = (uint32_t)&good;
}

static void run(const char *what, function f)
{
    faults = 0;
    d.product = -1;
    int sum = 0;
    for (int k = 0; k < 300; ++k) sum = f(&d, 100);
    uint32_t bits;
    memcpy(&bits, &d.product, 4);
    printf("%-10s %d %08x", what, sum, bits);
    int *old = d.from;
    d.from = closed;
    sum = f(&d, 2);
    d.from = old;
    printf("  faults %d, the last at %d with %d %d, sum %d\n", faults, fault_at, fault_eax, fault_ecx, sum);
}

int main(void)
{
    struct sigaction action = {.sa_flags = SA_SIGINFO};
    action.sa_sigaction = fault;
    sigaction(SIGSEGV, &action, NULL);
    sigaction(SIGBUS, &action, NULL);
    where = mmap(NULL, 4096, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_ANON | MAP_PRIVATE, -1, 0);
    closed = mmap(NULL, 65536, PROT_NONE, MAP_ANON | MAP_PRIVATE, -1, 0);
    closed += 8192;
    memcpy(where, code, sizeof(code));
    function f = (function)where;
    int two = 2;
    d.a = 1e-30f, d.b = 1e-10f, d.from = &two;

    unsigned normal = _mm_getcsr();
    for (int round = 0; round < 2; ++round) {
        run("normal", f);
        _mm_setcsr(normal | 0x8040);
        run("flushing", f);
        _mm_setcsr((normal & ~0x6000u) | 0x4000);
        run("up", f);
        _mm_setcsr(normal);
        where[30] = (uint8_t)(6 + round);
        run("changed", f);
    }
    munmap(where, 4096);
    uint8_t *again = mmap(where, 4096, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_ANON | MAP_PRIVATE | MAP_FIXED, -1, 0);
    memcpy(again, code, sizeof(code));
    again[31] = 0x2b; /* sub eax, [ebx] */
    run("replaced", (function)again);
    return 0;
}
