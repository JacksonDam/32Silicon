// Code that ran before the program handles faults, or before the page after it was there, is as fast in another rounding mode as code that did not.
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/time.h>
#include <sys/ucontext.h>
#include <xmmintrin.h>

enum { CALLS = 100000, TRIES = 9 };

/* xmm0 = xmm1 * *(double *)ecx, xmm2 += xmm0 */
static const uint8_t code[] = {
    0x0f, 0x28, 0xc1,       /* movaps xmm0, xmm1 */
    0xf2, 0x0f, 0x59, 0x01, /* mulsd xmm0, [ecx] */
    0xf2, 0x0f, 0x58, 0xd0, /* addsd xmm2, xmm0 */
    0xc3,
};

static double number = 1.25, seen;

static double now(void)
{
    struct timeval t;
    gettimeofday(&t, NULL);
    return t.tv_sec + t.tv_usec * 1e-6;
}

static double loop(const uint8_t *function, const double *from, int n)
{
    double sum;
    __asm__ volatile("movsd %4, %%xmm1\n xorps %%xmm2, %%xmm2\n 1: call *%3\n decl %1\n jnz 1b\n movsd %%xmm2, %0"
                     : "=m"(sum), "+d"(n) : "c"(from), "S"(function), "m"(number) : "xmm0", "xmm1", "xmm2", "memory", "cc");
    return sum;
}

static void fault(int signal_number, siginfo_t *info, void *context)
{
    ucontext_t *u = context;
    memcpy(&seen, &u->uc_mcontext->__fs.__fpu_xmm0, sizeof(seen));
    u->uc_mcontext->__ss.__ecx = (uint32_t)&number;
}

static double best(const uint8_t *function, double *sum)
{
    double least = 1e9;
    for (int k = 0; k < TRIES; ++k) {
        double t = now();
        *sum += loop(function, &number, CALLS);
        t = now() - t;
        if (t < least) least = t;
    }
    return least;
}

static uint8_t *place(int pages)
{
    return mmap(NULL, (size_t)pages * 4096, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_ANON | MAP_PRIVATE, -1, 0);
}

int main(void)
{
    uint8_t *area = place(24), *closed = mmap(NULL, 65536, PROT_NONE, MAP_ANON | MAP_PRIVATE, -1, 0);
    uint8_t *before = area, *later = area + 8 * 4096, *edge = area + 20 * 4096 - 14, *next = area + 20 * 4096;
    double sum = 0;
    memcpy(before, code, sizeof(code));
    memcpy(later, code, sizeof(code));
    memcpy(edge, code, sizeof(code));
    munmap(next, 4 * 4096);
    sum += loop(before, &number, 1000) + loop(edge, &number, 1000);

    struct sigaction action = {.sa_flags = SA_SIGINFO};
    action.sa_sigaction = fault;
    sigaction(SIGSEGV, &action, NULL);
    sigaction(SIGBUS, &action, NULL);
    mmap(next, 4 * 4096, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_ANON | MAP_PRIVATE | MAP_FIXED, -1, 0);

    unsigned normal = _mm_getcsr();
    _mm_setcsr(normal | 0x8040);
    double expected = best(later, &sum), handled = best(before, &sum), grown = best(edge, &sum);
    printf("handler %s, page %s, sum %g\n", handled < 6 * expected ? "fast" : "slow", grown < 6 * expected ? "fast" : "slow", sum);
    double got = loop(before, (const double *)(void *)(closed + 32768), 3);
    printf("fault with %g, sum %g\n", seen, got);
    _mm_setcsr(normal);
    return 0;
}
