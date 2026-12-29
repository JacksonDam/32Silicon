#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/ucontext.h>
#include <xmmintrin.h>

/* An operation on a register that the instruction before it has set, whose memory operand cannot be read at first.
   The handler sees the move done, makes the page readable and returns to the operation. */

static uint8_t *page;
static uint32_t faults, moved[4];
extern const uint8_t add_at[], mul_at[], sub_at[];

float add_moved(const float *a, const float *b);
__asm__(".text\n.align 4, 0x90\n.globl _add_moved\n_add_moved: movl 4(%esp), %eax\n movl 8(%esp), %ecx\n movups (%eax), %xmm1\n"
        " xorps %xmm2, %xmm2\n movaps %xmm1, %xmm2\n.globl _add_at\n_add_at: addss (%ecx), %xmm2\n"
        " movaps %xmm2, %xmm3\n.globl _mul_at\n_mul_at: mulss 16384(%ecx), %xmm3\n"
        " movaps %xmm3, %xmm2\n.globl _sub_at\n_sub_at: subss 32768(%ecx), %xmm2\n"
        " subl $4, %esp\n movss %xmm2, (%esp)\n flds (%esp)\n addl $4, %esp\n ret\n");

static void on_fault(int sig, siginfo_t *info, void *context)
{
    const ucontext_t *u = context;
    const uint8_t *pc = (const uint8_t *)u->uc_mcontext->__ss.__eip;
    const char *where = pc == add_at ? "add" : pc == mul_at ? "mul" : pc == sub_at ? "sub" : "elsewhere";
    memcpy(moved, pc == mul_at ? &u->uc_mcontext->__fs.__fpu_xmm3 : &u->uc_mcontext->__fs.__fpu_xmm2, 16);
    printf("%s: page %u, target %08x %08x %08x %08x\n", where, (unsigned)(((uint8_t *)info->si_addr - page) >> 14), moved[0],
           moved[1], moved[2], moved[3]);
    ++faults;
    mprotect((void *)((uintptr_t)info->si_addr & ~16383u), 16384, PROT_READ);
}

int main(void)
{
    static const float in[4] = {3, 5, 7, 11};
    struct sigaction act = {.sa_flags = SA_SIGINFO};
    act.sa_sigaction = on_fault;
    sigaction(SIGBUS, &act, NULL);
    sigaction(SIGSEGV, &act, NULL);
    page = mmap(NULL, 4 * 16384, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0);
    page = (uint8_t *)(((uintptr_t)page + 16383) & ~(uintptr_t)16383);
    for (int k = 0; k < 3; ++k) *(float *)(page + 16384 * k) = (float)(k + 2);
    for (int run = 0; run < 3; ++run) {
        float sum = 0;
        mprotect(page, 3 * 16384, PROT_NONE);
        for (int k = 0; k < 2000; ++k) {
            if (run && k == 1000) mprotect(page + 16384 * run, 16384, PROT_NONE);
            sum += add_moved(in, (const float *)page);
        }
        printf("run %d: %g, %u faults\n", run, sum, faults);
    }
    return 0;
}
