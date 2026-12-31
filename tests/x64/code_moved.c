// environment: X64_JIT_AFTER=1
// expected
// Code that Mach calls put in place, copy, map again and take away. Rosetta refuses to write to code that has run.
#include <mach/mach.h>
#include <mach/mach_vm.h>
#include <pthread.h>
#include <setjmp.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>

enum { SIZE = 0x8000 };
static jmp_buf out;
static void caught(int number) { siglongjmp(out, number); }

static void code(uint8_t *at, int value)
{
    memset(at, 0xcc, SIZE);
    at[0] = 0xb8;
    memcpy(at + 1, &value, 4);
    at[5] = 0xc3;
    memcpy(at + 0x5000, at, 6);
}

static int run(mach_vm_address_t at)
{
    int sum = 0, number = sigsetjmp(out, 1);
    if (number) return -1;
    for (int k = 0; k < 20; ++k) sum += ((int (*)(void))at)() + ((int (*)(void))(at + 0x5000))();
    return sum / 40;
}

int main(void)
{
    signal(SIGSEGV, caught);
    signal(SIGBUS, caught);
    mach_port_t task = mach_task_self();
    mach_vm_address_t a = 0, b = 0, source = 0;
    vm_prot_t now, most;
    printf("%d %d %d\n", mach_vm_allocate(task, &a, SIZE, VM_FLAGS_ANYWHERE), mach_vm_allocate(task, &b, SIZE, VM_FLAGS_ANYWHERE),
           mach_vm_allocate(task, &source, SIZE, VM_FLAGS_ANYWHERE));
    printf("not yet code %d\n", run(a));
    code((uint8_t *)a, 5);
    printf("%d %d\n", mach_vm_protect(task, a, SIZE, 0, VM_PROT_READ | VM_PROT_EXECUTE), run(a));
    mach_vm_protect(task, a, SIZE, 0, VM_PROT_READ | VM_PROT_WRITE);
    code((uint8_t *)a, 6);
    printf("%d %d\n", mach_vm_protect(task, a, SIZE, 0, VM_PROT_READ | VM_PROT_WRITE | VM_PROT_EXECUTE), run(a));
    code((uint8_t *)source, 7);
    printf("%d %d\n", mach_vm_write(task, a, (vm_offset_t)source, SIZE), run(a));
    code((uint8_t *)source, 8);
    printf("%d %d\n", mach_vm_copy(task, source, SIZE, a), run(a));
    mach_vm_address_t c = 0;
    printf("%d %d", mach_vm_remap(task, &c, SIZE, 0, VM_FLAGS_ANYWHERE, task, a, 0, &now, &most, VM_INHERIT_NONE), run(c));
    printf(" %d\n", (now & VM_PROT_EXECUTE) != 0);
    printf("%d %d\n", mach_vm_deallocate(task, c, SIZE), run(c));
    void *d = mmap((void *)a, SIZE, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE | MAP_FIXED, -1, 0);
    printf("%d %d\n", d == (void *)a, run(a));
    printf("%d %d\n", munmap((void *)b, SIZE), run(b));
    uint8_t *e = mmap(NULL, SIZE, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_ANON | MAP_PRIVATE | MAP_JIT, -1, 0);
    for (int k = 0; k < 3; ++k) {
        code(e, 20 + k);
        printf("%d\n", run((mach_vm_address_t)e));
        mprotect(e, SIZE, PROT_READ | PROT_WRITE);
        printf("%d\n", run((mach_vm_address_t)e));
        mprotect(e, SIZE, PROT_READ | PROT_EXEC);
        printf("%d\n", run((mach_vm_address_t)e));
        mprotect(e, SIZE, PROT_READ | PROT_WRITE | PROT_EXEC);
    }
    return 0;
}
