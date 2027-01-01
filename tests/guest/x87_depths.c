#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/ucontext.h>
#include <xmmintrin.h>

/* The same code met with the x87 stack at every depth and with every top: a recursive function that keeps values on the
   stack over its calls, a function and a loop called with one to six values already there, blocks that also hand packed
   values to each other, and a fault in such code, before and after it has run at other depths. */
static double v[4] = {1.25, 0.5, -2.75, 3.0};
static uint8_t image[512] __attribute__((aligned(16)));
static uint8_t *page;

extern double tree(const double *p, int n);
extern void leaf(const double *p);
extern double sums(const double *p, int n);
extern void stop(const double *a, const double *b);
extern uint8_t stop_at[];
extern __m128 mixed(const double *p, __m128 x, int n);

__asm__(".text\n.globl _tree, _leaf, _sums, _stop, _stop_at, _mixed\n"
        "_tree: movl 8(%esp), %eax\n testl %eax, %eax\n jnz 1f\n movl 4(%esp), %eax\n fldl (%eax)\n ret\n"
        "1: decl %eax\n pushl %eax\n pushl 8(%esp)\n call _tree\n call _tree\n addl $8, %esp\n faddp\n fmull _half\n"
        " movl 4(%esp), %eax\n fmull 24(%eax)\n fsubl 8(%eax)\n ret\n"
        "_leaf: movl 4(%esp), %eax\n fldl (%eax)\n fmull 8(%eax)\n fldl 16(%eax)\n fmull 24(%eax)\n faddp\n ret\n"
        "_sums: movl 4(%esp), %eax\n movl 8(%esp), %ecx\n fldz\n"
        "1: fldl (%eax)\n fmull 8(%eax)\n faddp\n fldl 16(%eax)\n fsubrp\n decl %ecx\n jnz 1b\n ret\n"
        "_stop: movl 4(%esp), %eax\n movl 8(%esp), %ecx\n fldl (%eax)\n fmull 8(%eax)\n fld %st(0)\n"
        "_stop_at: faddl (%ecx)\n fmulp\n fstp %st(0)\n ret\n"
        "_mixed: movl 4(%esp), %eax\n movl 8(%esp), %ecx\n movaps %xmm0, %xmm1\n"
        "1: addps %xmm1, %xmm0\n fldl (%eax)\n testl $1, %ecx\n jz 2f\n shufps $0x39, %xmm0, %xmm0\n fldl 8(%eax)\n fmulp\n"
        "2: mulps %xmm1, %xmm0\n fstpl 24(%eax)\n unpcklps %xmm0, %xmm1\n decl %ecx\n jnz 1b\n addps %xmm1, %xmm0\n ret\n"
        ".data\n.align 3\n_half: .double 0.5\n.text\n");

static void show(const char *name)
{
    printf("%s: sw %04x tag %02x", name, *(uint16_t *)(image + 2), image[4]);
    for (int k = 0; k < 8; ++k) printf(" %016llx:%04x", *(unsigned long long *)(image + 32 + 16 * k), *(uint16_t *)(image + 40 + 16 * k));
    printf("\n");
}

static void at(int depth, int turn, void (*call)(void))
{
    __asm__ volatile("fninit");
    for (int k = 0; k < turn; ++k) __asm__ volatile("fincstp");
    for (int k = 0; k < depth; ++k) __asm__ volatile("fldpi");
    call();
    __asm__ volatile("fxsave %0\n fninit" : "=m"(image));
}

static void call_leaf(void) { leaf(v); }
static void call_sums(void) { __asm__ volatile("" : : "t"(sums(v, 5))); __asm__ volatile("fldl %0" : : "m"(v[0])); }
static void call_stop(void) { stop(v, v + 2); }

static int faults;

static void handler(int number, siginfo_t *info, void *context)
{
    ucontext_t *uc = context;
    printf("fault %d: %+d", ++faults, (int)(uc->uc_mcontext->__ss.__eip - (uint32_t)stop_at));
    memcpy(image, &uc->uc_mcontext->__fs.__fpu_fcw, 288);
    show("");
    mprotect(page, 0x4000, PROT_READ | PROT_WRITE);
    for (int k = 0; k < 40; ++k) at(k % 5, k / 5, call_stop);
    (void)number;
    (void)info;
}

int main(void)
{
    static void (*const calls[])(void) = {call_leaf, call_sums, call_stop};
    static const char *const names[] = {"leaf", "sums", "stop"};
    __asm__ volatile("fninit");
    for (int n = 0; n < 12; ++n) printf("tree %d: %.17g\n", n, tree(v, n % 7));
    for (int c = 0; c < 3; ++c) {
        uint32_t hash = 0;
        for (int k = 0; k < 400; ++k) {
            at(k % 6, k / 7 % 8, calls[c]);
            for (int n = 0; n < 160; ++n) hash = hash * 31 + (n < 6 || n >= 24 ? image[n] : 0);
        }
        printf("%08x ", hash);
        show(names[c]);
    }
    uint32_t hash = 0;
    for (int k = 0; k < 60; ++k) {
        __asm__ volatile("fninit");
        for (int n = 0; n < k % 8; ++n) __asm__ volatile("fdecstp");
        v[3] = 3.0;
        uint32_t f[4];
        _mm_storeu_ps((float *)f, mixed(v, _mm_set_ps(1 - k * 0.01f, 0.5f, 0.25f + k * 0.02f, 0.75f), 1 + k % 5));
        for (int n = 0; n < 4; ++n) hash = hash * 31 + f[n];
        if (k % 20 == 9) printf("mixed %d: %08x %08x %08x %08x, %.17g\n", k, f[0], f[1], f[2], f[3], v[3]);
    }
    printf("mixed: %08x\n", hash);
    v[3] = 3.0;

    page = mmap(NULL, 0x8000, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    page = (uint8_t *)(((uint32_t)page + 0x3fff) & ~0x3fffu);
    *(double *)page = 7.5;
    struct sigaction action;
    memset(&action, 0, sizeof(action));
    action.sa_sigaction = handler;
    action.sa_flags = SA_SIGINFO;
    sigaction(SIGBUS, &action, NULL);
    sigaction(SIGSEGV, &action, NULL);
    for (int k = 0; k < 3; ++k) {
        mprotect(page, 0x4000, PROT_NONE);
        __asm__ volatile("fninit");
        for (int n = 0; n < k; ++n) __asm__ volatile("fld1");
        stop(v, (double *)page);
        __asm__ volatile("fxsave %0\n fninit" : "=m"(image));
        show("after");
    }
    return 0;
}
