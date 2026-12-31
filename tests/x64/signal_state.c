/* The floating-point state in a handler, and what is left of the interrupted one afterwards. */
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static uint32_t mxcsr, new_mxcsr = 0x1f80;
static uint16_t control, status, tags;

static void handler(int number)
{
    struct { uint16_t control, a, status, b, tags, c, rest[8]; } env;
    __asm__ volatile("stmxcsr %0\n fnstenv %1" : "=m"(mxcsr), "=m"(env));
    control = env.control;
    status = env.status & 0x3800;
    tags = env.tags;
    __asm__ volatile("fninit\n fldpi\n fldpi\n fldpi\n fldpi\n fldpi\n ldmxcsr %0\n pxor %%xmm3, %%xmm3\n pxor %%xmm12, %%xmm12" : : "m"(new_mxcsr) : "xmm3", "xmm12");
}

int main(void)
{
    signal(SIGUSR1, handler);
    for (int k = 0; k < 40; ++k) {
        uint16_t down = 0x77f, usual = 0x37f, after = 0;
        uint32_t up = 0x5f80, normal = 0x1f80, sse = 0;
        double a = 0, b = 0, c = 0, one = 1.5 + k, three = 3;
        uint64_t x[2] = {0, 0};
        long result = 0x2000000 | 37, pid = getpid();
        __asm__ volatile("fldcw %[down]\n ldmxcsr %[up]\n movsd %[one], %%xmm12\n fldl %[one]\n fldl %[three]\n fld1\n"
                         "movq %[pid], %%rdi\n movl $30, %%esi\n syscall\n"
                         "fstpl %[a]\n fstpl %[b]\n fstpl %[c]\n fnstcw %[after]\n stmxcsr %[sse]\n movsd %%xmm12, %[x]\n fldcw %[usual]\n ldmxcsr %[normal]"
                         : "+a"(result), [a] "=m"(a), [b] "=m"(b), [c] "=m"(c), [after] "=m"(after), [sse] "=m"(sse), [x] "=m"(x)
                         : [down] "m"(down), [up] "m"(up), [one] "m"(one), [three] "m"(three), [pid] "r"(pid), [usual] "m"(usual), [normal] "m"(normal)
                         : "rcx", "r11", "rdi", "rsi", "cc", "memory", "xmm12");
        if (k % 20 == 0 || a != 1 || b != 3 || c != one)
            printf("%d: handler mxcsr %x control %x top %x tags %x, after %g %g %g control %x mxcsr %x %d\n", k, mxcsr, control, status, tags, a, b, c, after, sse, !memcmp(x, &one, 8));
    }
    return 0;
}
