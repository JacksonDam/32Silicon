#pragma once

#include "../log.h"
#include "../record.h"
#include "backend.h"

#include <dlfcn.h>
#include <execinfo.h>
#include <mach/mach.h>
#include <mach/mach_vm.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/ucontext.h>
#include <unistd.h>

extern void *_NSConcreteMallocBlock[32], *_NSConcreteStackBlock[32];

static int fault_read(uint64_t from, void *to, size_t size)
{
    mach_vm_size_t got = 0;
    return from > 0x10000 && !mach_vm_read_overwrite(mach_task_self(), from, size, (mach_vm_address_t)(uintptr_t)to, &got) && got == size;
}

static void fault_name(const char *what, uint64_t address)
{
    Dl_info in;
    address &= UINT64_C(0x7fffffffffff);
    if (!address || !dladdr((void *)(uintptr_t)address, &in) || !in.dli_fname) return;
    const char *file = strrchr(in.dli_fname, '/');
    fprintf(s32_log_stream(), "32silicon: %s is in %s, %s + %llu\n", what, file ? file + 1 : in.dli_fname, in.dli_sname ? in.dli_sname : "?",
            (unsigned long long)(address - (uint64_t)(uintptr_t)(in.dli_sname ? in.dli_saddr : in.dli_fbase)));
}

/* a block that falls over while it is thrown away leaves no caller behind, only the code it would have run */
static void fault_blocks(uint64_t *found, int *count, const uint64_t *words, size_t n)
{
    for (size_t k = 0; k < n && *count < 4; ++k) {
        const uint64_t at = words[k] & UINT64_C(0x7fffffffffff);
        struct { uint64_t isa; uint32_t flags, reserved; uint64_t invoke, descriptor; } block;
        if (at & 7 || !fault_read(at, &block, sizeof(block))) continue;
        block.isa &= UINT64_C(0x7fffffffffff);
        if (block.isa != (uintptr_t)_NSConcreteMallocBlock && block.isa != (uintptr_t)_NSConcreteStackBlock) continue;
        int known = 0;
        for (int i = 0; i < *count; ++i) known |= found[i] == at;
        if (known) continue;
        found[(*count)++] = at;
        fault_name("a block at hand", block.invoke);
    }
}

static void fault_names(const ucontext_t *context)
{
    if (!context) return;
#if defined(__arm64__)
    const uint64_t *registers = context->uc_mcontext->__ss.__x, stack = arm_thread_state64_get_sp(context->uc_mcontext->__ss);
    const size_t count = 29;
    fault_name("the fault", arm_thread_state64_get_pc(context->uc_mcontext->__ss));
    fault_name("its caller", arm_thread_state64_get_lr(context->uc_mcontext->__ss));
#else
    const uint64_t *registers = &context->uc_mcontext->__ss.__rax, stack = context->uc_mcontext->__ss.__rsp;
    const size_t count = 16;
    fault_name("the fault", context->uc_mcontext->__ss.__rip);
#endif
    uint64_t found[4], words[64];
    int blocks = 0;
    fault_blocks(found, &blocks, registers, count);
    if (fault_read(stack, words, sizeof(words))) fault_blocks(found, &blocks, words, 64);
}

static const char *fault_function(const ucontext_t *context)
{
    Dl_info in;
#if defined(__arm64__)
    const uint64_t at = context ? arm_thread_state64_get_pc(context->uc_mcontext->__ss) & UINT64_C(0x7fffffffffff) : 0;
#else
    const uint64_t at = context ? context->uc_mcontext->__ss.__rip : 0;
#endif
    return at && dladdr((void *)(uintptr_t)at, &in) && in.dli_sname ? in.dli_sname : "?";
}

/* the last words of a process that a fault, or a framework that found something broken, brings down */
static void fault_report(int signal_number, const void *address, const ucontext_t *context)
{
    static pthread_t reporter;
    pthread_t nobody = NULL;
    s32_leave_to_exit("a fault of the system's code");
    if (__atomic_compare_exchange_n(&reporter, &nobody, pthread_self(), 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST)) {
        /* some of it may wait forever for something that the broken thread holds */
        signal(SIGALRM, SIG_DFL);
        alarm(5);
        fprintf(s32_log_stream(), "32silicon: host fault %d at %p\n", signal_number, address);
        fflush(s32_log_stream());
        void *frames[48];
        int count = backtrace(frames, 48);
        backtrace_symbols_fd(frames, count, s32_log_fd());
        s32_record_fault(signal_number, fault_function(context));
        fault_names(context);
        cpu_report_current("host fault");
        cpu_report_threads();
    } else if (!pthread_equal(nobody, pthread_self())) {
        sleep(6);
    }
    signal(signal_number, SIG_DFL);
    raise(signal_number);
}
