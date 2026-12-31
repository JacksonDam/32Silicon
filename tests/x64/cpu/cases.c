/* Random x86_64 instructions with random registers and memory. The same source is built twice: for x86_64 a case runs on
   the processor (or Rosetta), for arm64 on src/x64. tests/x64_cpu.py compares the two, or ours with a recording.

     cpu_cases hash FAMILY SEED FIRST COUNT    4 bytes for each case
     cpu_cases show FAMILY SEED FIRST COUNT    a line for each case
     cpu_cases code FAMILY SEED FIRST COUNT    only the instructions */
#include <signal.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#define BASE 0x10000000000ull
#define CODE_SIZE 0x40000
#define CASE_SIZE 512
#define DATA (BASE + 0x100000)
#define DATA_SIZE 0x8000
#define SCRATCH (DATA + 0x3000) /* the bytes that are compared, across a 16 KB page's end */
#define SCRATCH_SIZE 0x1400
#define STACK (SCRATCH + SCRATCH_SIZE - 0x100)

enum { F_CF = 1, F_PF = 4, F_AF = 16, F_ZF = 64, F_SF = 128, F_DF = 1024, F_OF = 2048 };
#define F_ARITH (F_CF | F_PF | F_AF | F_ZF | F_SF | F_OF)

enum { RAX, RCX, RDX, RBX, RSP, RBP, RSI, RDI };

struct state {
    uint64_t r[16];
    uint64_t flags;
    uint64_t pad;
    uint8_t fx[512] __attribute__((aligned(16)));
};

struct state in_state, out_state;
uint64_t case_code;

#if defined(__x86_64__)
extern char case_exit[];
void case_run(void);
uint64_t case_rsp;
__asm__(
    ".globl _case_run\n_case_run:\n"
    "push %rbx\npush %rbp\npush %r12\npush %r13\npush %r14\npush %r15\npush %rax\n"
    "mov %rsp, _case_rsp(%rip)\n"
    "lea _in_state(%rip), %rdi\n"
    "fxrstor64 144(%rdi)\n"
    "push 128(%rdi)\npopfq\n"
    "mov 0(%rdi), %rax\nmov 8(%rdi), %rcx\nmov 16(%rdi), %rdx\nmov 24(%rdi), %rbx\nmov 32(%rdi), %rsp\nmov 40(%rdi), %rbp\n"
    "mov 48(%rdi), %rsi\nmov 64(%rdi), %r8\nmov 72(%rdi), %r9\nmov 80(%rdi), %r10\nmov 88(%rdi), %r11\nmov 96(%rdi), %r12\n"
    "mov 104(%rdi), %r13\nmov 112(%rdi), %r14\nmov 120(%rdi), %r15\nmov 56(%rdi), %rdi\n"
    "jmp *_case_code(%rip)\n"
    ".globl _case_exit\n_case_exit:\n"
    "mov %rdi, 56+_out_state(%rip)\n"
    "lea _out_state(%rip), %rdi\n"
    "mov %rax, 0(%rdi)\nmov %rcx, 8(%rdi)\nmov %rdx, 16(%rdi)\nmov %rbx, 24(%rdi)\nmov %rsp, 32(%rdi)\nmov %rbp, 40(%rdi)\n"
    "mov %rsi, 48(%rdi)\nmov %r8, 64(%rdi)\nmov %r9, 72(%rdi)\nmov %r10, 80(%rdi)\nmov %r11, 88(%rdi)\nmov %r12, 96(%rdi)\n"
    "mov %r13, 104(%rdi)\nmov %r14, 112(%rdi)\nmov %r15, 120(%rdi)\n"
    "mov _case_rsp(%rip), %rsp\n"
    "pushfq\npop 128(%rdi)\n"
    "fxsave64 144(%rdi)\n"
    "cld\nfninit\npush $0x1f80\nldmxcsr (%rsp)\npop %rax\n"
    "pop %rax\npop %r15\npop %r14\npop %r13\npop %r12\npop %rbp\npop %rbx\nret\n");
#define EXIT ((uint64_t)case_exit)
static void code_ready(void) {}
#else
#include "../../../src/x64/cpu.h"
#define EXIT X64_RETURN
void x64_call_host(struct x64_cpu *c, uint64_t function)
{
    fprintf(stderr, "the program left its code: %#llx\n", function);
    abort();
}
uint64_t x64_tagged_class(uint64_t object) { return 0; }
void x64_wanted(struct x64_cpu *c) { c->wanted = 0; }
uint64_t x64_function_start(uint64_t address) { return 0; }
struct x64_image *x64_image_at(uint64_t address) { return NULL; }
int x64_constant(uint64_t address) { return 0; }
int x64_thread_place(uint64_t variable, unsigned long *key, uint64_t *offset) { return 0; }
int x64_thread_variable(struct x64_cpu *c) { abort(); }
int x64_direct(uint64_t function) { return X64_BY_DISPATCHER; }
int x64_takes_result(uint64_t return_address) { return 0; }
void x64_caught(struct x64_cpu *c, void *exception) { abort(); }
void x64_system_call(struct x64_cpu *c) { abort(); }
void x64_signal(struct x64_cpu *c, int number, int code, uint64_t address)
{
    fprintf(stderr, "signal %d at %#llx\n", number, c->rip);
    abort();
}
void x64_signals_in_system(struct x64_cpu *c) { abort(); }
unsigned long x64_thread_key(void) { return 0; }
const char x64_entry_common[1];
struct x64_cpu *x64_this_thread(void)
{
    static struct x64_cpu cpu __attribute__((aligned(64)));
    return &cpu;
}
static void code_ready(void) { x64_code_changed(BASE, CODE_SIZE); }
static void case_run(void)
{
    struct x64_cpu *c = x64_this_thread();
    memcpy(c->r, in_state.r, 128);
    c->rip = case_code;
    x64_flags(c);
    c->flags = in_state.flags;
    x64_fxrstor(c, in_state.fx, 1);
    x64_run(c);
    memcpy(out_state.r, c->r, 128);
    out_state.flags = x64_flags(c);
    x64_fxsave(c, out_state.fx, 1);
}
#endif

static uint64_t rng;

static uint64_t rnd(void)
{
    uint64_t z = rng += 0x9e3779b97f4a7c15ull;
    z = (z ^ z >> 30) * 0xbf58476d1ce4e5b9ull;
    z = (z ^ z >> 27) * 0x94d049bb133111ebull;
    return z ^ z >> 31;
}

static unsigned pick(unsigned n) { return (unsigned)((rnd() >> 32) * n >> 32); }
static int one_in(unsigned n) { return pick(n) == 0; }

static uint64_t number(void)
{
    static const uint64_t some[] = {0, 1, 2, 0x7f, 0x80, 0xff, 0x7fff, 0x8000, 0xffff, 0x7fffffff, 0x80000000, 0xffffffff,
                                    0x7fffffffffffffff, 0x8000000000000000, 0xffffffffffffffff, 0xfffffffffffffffe,
                                    0xffffffff80000000, 0xffffffffffff8000, 0xffffffffffffff80, 0x100000000, 10, 63, 64};
    switch (pick(4)) {
    case 0: return some[pick(sizeof(some) / 8)];
    case 1: return rnd() >> pick(64);
    case 2: return (uint64_t)((int64_t)rnd() >> pick(64));
    default: return rnd();
    }
}

struct maker {
    uint8_t *p;
    uint32_t undefined; /* flags that no manual describes at this point */
    uint16_t kept;      /* registers that hold addresses or counts and may not change */
    uint8_t c1;         /* Rosetta leaves C1 as it was when something is loaded */
    uint8_t sequence;   /* more than one instruction */
    uint8_t mx;         /* MXCSR's exception flags are compared */
    int8_t depth;       /* of the x87 stack; full and empty registers are not where Rosetta is to be trusted */
    int8_t used_base, used_index;
};

static struct maker m;

static void b(unsigned v) { *m.p++ = (uint8_t)v; }
static void le(uint64_t v, unsigned n) { while (n--) b((unsigned)v & 0xff), v >>= 8; }

static int kept(unsigned r) { return m.kept >> r & 1; }

/* a register that may be written */
static unsigned target(void)
{
    unsigned r;
    do r = pick(16); while (r == RSP || kept(r));
    return r;
}

static unsigned any(void) { return pick(16); }

enum { MEM = 1, REG = 2, WRITTEN = 4, BYTE = 8, XREG = 16, MMREG = 32, NO_LOCK = 64 };

struct operand {
    int mem;
    unsigned rm, index, base, scale, mod; /* index or base 16: none; 17: rip */
    int32_t disp;
    uint64_t at;
};

/* a place in memory of that size, and registers that give its address */
static struct operand memory_at(uint64_t at)
{
    struct operand o = {.mem = 1, .index = 16, .at = at};
    if (one_in(5) || (m.sequence && m.used_base < 0)) {
        o.base = 17;
        return o;
    }
    o.base = m.used_base >= 0 ? (unsigned)m.used_base : pick(16);
    if (m.used_base < 0 && (o.base == RSP || kept(o.base))) {
        o.base = 17;
        return o;
    }
    if (pick(2)) o.index = m.used_index >= 0 ? (unsigned)m.used_index : pick(16);
    if (o.index == RSP || o.index == o.base || (m.used_index < 0 && o.index < 16 && (kept(o.index) || m.sequence))) o.index = 16;
    o.scale = pick(4);
    if (m.used_base < 0) {
        in_state.r[o.base] = at - (one_in(3) ? 0 : (uint64_t)(int64_t)(int32_t)(pick(2) ? pick(256) - 128 : rnd() >> pick(20)));
        m.used_base = (int8_t)o.base;
        m.kept |= 1u << o.base;
    }
    if (o.index < 16 && m.used_index < 0) {
        in_state.r[o.index] = pick(2) ? pick(256) : (uint64_t)(int64_t)(int32_t)(rnd() & 0xffffff) - 0x800000;
        m.used_index = (int8_t)o.index;
        m.kept |= 1u << o.index;
    }
    int64_t disp = (int64_t)(at - in_state.r[o.base] - (o.index < 16 ? in_state.r[o.index] << o.scale : 0));
    if (disp != (int32_t)disp) {
        o.index = 16;
        disp = (int64_t)(at - in_state.r[o.base]);
        if (disp != (int32_t)disp) {
            o.base = 17;
            return o;
        }
    }
    o.disp = (int32_t)disp;
    o.mod = !disp && (o.base & 7) != 5 && pick(4) ? 0 : disp == (int8_t)disp && pick(8) ? 1 : 2;
    return o;
}

/* Several instructions share a base and an index, which are chosen before the first one. */
static void begin_sequence(void)
{
    if (pick(4)) memory_at(SCRATCH + 0x800);
    m.sequence = 1;
}

static uint64_t place(unsigned size, unsigned align)
{
    uint64_t at = SCRATCH + 0x100 + pick(0x1000 - 64);
    if (one_in(16)) at = SCRATCH + 0x1000 - pick(size + 1); /* the page's end */
    if (align > 1) return at & ~(uint64_t)(align - 1);
    return one_in(3) ? at : at & ~(uint64_t)(size - 1);
}

static struct operand memory(unsigned size, unsigned align) { return memory_at(place(size, align)); }
static struct operand reg(unsigned r) { return (struct operand){.rm = r}; }

/* prefix 0, 66, f2 or f3 (or several bytes, lowest first); op with its map as in cpu.h; after: bytes that follow */
static void encode(uint32_t prefix, int w, unsigned op, unsigned r, struct operand o, int byte_regs, unsigned after)
{
    unsigned rex = (w ? 8u : 0) | (r >> 3 & 1) << 2;
    for (; prefix; prefix >>= 8) b(prefix & 0xff);
    if (o.mem) rex |= (o.index < 16 ? o.index >> 3 & 1 : 0) << 1 | (o.base < 16 ? o.base >> 3 & 1 : 0);
    else rex |= o.rm >> 3 & 1;
    int need = (byte_regs & 1 && r >= 4 && r < 8 && pick(2)) || (byte_regs & 2 && !o.mem && o.rm >= 4 && o.rm < 8 && pick(2));
    if (rex || need || one_in(24)) b(0x40 | rex);
    if (op >= 0x100) b(0x0f);
    if (op >= 0x300) b(0x3a);
    else if (op >= 0x200) b(0x38);
    b(op & 0xff);
    r &= 7;
    if (!o.mem) {
        b(0xc0 | r << 3 | (o.rm & 7));
        return;
    }
    if (o.base == 17) {
        b(r << 3 | 5);
        uint64_t next = (uint64_t)m.p + 4 + after;
        le(o.at - next, 4);
        return;
    }
    if (o.index < 16 || (o.base & 7) == 4 || one_in(16)) {
        b(o.mod << 6 | r << 3 | 4);
        b(o.scale << 6 | (o.index < 16 ? o.index & 7 : 4) << 3 | (o.base & 7));
    } else {
        b(o.mod << 6 | r << 3 | (o.base & 7));
    }
    if (o.mod == 1) b((unsigned)o.disp & 0xff);
    else if (o.mod == 2) le((uint64_t)(int64_t)o.disp, 4);
}

static void flags_done(uint32_t written, uint32_t undefined)
{
    m.undefined = (m.undefined & ~written) | undefined;
}

static unsigned size_of(int with_byte)
{
    static const uint8_t sizes[] = {8, 4, 8, 4, 2, 1, 8, 4};
    unsigned s = sizes[pick(8)];
    return s == 1 && !with_byte ? 4 : s;
}

/* an integer instruction with a ModRM byte: op for bytes, op + 1 for the rest (or only op when narrow is 0) */
static struct operand rm_any(unsigned size, int written, int mem_only)
{
    if (mem_only || pick(5) < 2) return memory(size, 1);
    return reg(written ? target() : any());
}

static void int_op(unsigned op, unsigned size, unsigned r, struct operand o, unsigned after, uint32_t prefix)
{
    if (prefix == 0xf0 && size == 2 && (o.at & 15) == 15) prefix = 0; /* Rosetta loses some of these writes */
    encode(prefix | (size == 2 ? prefix ? 0x6600 : 0x66 : 0), size == 8, op, r, o, size == 1 ? 3 : 0, after);
}

/* without a REX prefix 4 to 7 are ah to bh, so writing them changes a to b */
static unsigned byte_target(unsigned size)
{
    unsigned r;
    do r = target(); while (size == 1 && r >= 4 && r < 8 && (kept(r - 4)));
    return r;
}

static struct operand written_rm(unsigned size)
{
    return pick(5) < 2 ? memory(size, 1) : reg(byte_target(size));
}

static void gen_alu(void)
{
    unsigned k = pick(8), size = size_of(1), wide = size > 1, form = pick(4);
    if ((k == 2 || k == 3) && (m.undefined & F_CF)) k = 0;
    uint32_t undefined = k == 1 || k == 4 || k == 6 ? F_AF : 0;
    if (form == 0) {
        struct operand o = written_rm(size);
        int_op(k << 3 | wide, size, any(), o, 0, o.mem && k != 7 && one_in(4) ? 0xf0 : 0);
    } else if (form == 1) {
        int_op(k << 3 | 2 | wide, size, byte_target(size), rm_any(size, 0, 0), 0, 0);
    } else if (form == 2 && !kept(RAX)) {
        if (size == 2) b(0x66);
        if (size == 8) b(0x48);
        b(k << 3 | 4 | wide);
        le(number(), size == 8 ? 4 : size);
    } else {
        struct operand o = written_rm(size);
        int small = wide && pick(2);
        unsigned n = small || !wide ? 1 : size == 2 ? 2 : 4;
        int_op(small ? 0x83 : 0x80 | wide, size, k, o, n, o.mem && k != 7 && one_in(4) ? 0xf0 : 0);
        le(number(), n);
    }
    flags_done(F_ARITH, undefined);
}

static void gen_move(void)
{
    unsigned size = size_of(1), wide = size > 1;
    struct operand o;
    switch (pick(12)) {
    case 0:
    case 1: int_op(0x88 | wide, size, any(), written_rm(size), 0, 0); return;
    case 2:
    case 3: int_op(0x8a | wide, size, byte_target(size), rm_any(size, 0, 0), 0, 0); return;
    case 4: {
        unsigned r = byte_target(size);
        if (size == 2) b(0x66);
        if (size == 8 || r > 7 || (size == 1 && r > 3 && pick(2))) b(0x40 | (size == 8 ? 8 : 0) | r >> 3);
        b((wide ? 0xb8 : 0xb0) | (r & 7));
        le(number(), size);
        return;
    }
    case 5: {
        unsigned n = size == 8 ? 4 : size;
        int_op(0xc6 | wide, size, 0, written_rm(size), n, 0);
        le(number(), n);
        return;
    }
    case 6:
    case 7: {
        unsigned from = 1 + pick(2), op = 0x1b6 | (from - 1) | (pick(2) ? 8 : 0);
        size = size_of(0);
        o = pick(5) < 2 ? memory(from, 1) : reg(any());
        encode(size == 2 ? 0x66 : 0, size == 8, op, target(), o, from == 1 ? 2 : 0, 0);
        return;
    }
    case 8:
        int_op(0x63, 8, target(), rm_any(4, 0, 0), 0, 0); /* Rosetta extends to 64 bits without REX.W too */
        return;
    case 9: {
        /* lea of anything */
        o = (struct operand){.mem = 1, .base = pick(16), .index = pick(18), .scale = pick(4), .disp = (int32_t)number()};
        if (o.index == RSP || o.index > 15) o.index = 16;
        o.mod = o.disp == (int8_t)o.disp && pick(2) ? 1 : 2;
        if (!pick(4) && (o.base & 7) != 5) o.mod = 0, o.disp = 0;
        size = size_of(0);
        int_op(0x8d, size, target(), o, 0, one_in(8) ? 0x67 : 0);
        return;
    }
    case 10: {
        unsigned r = byte_target(size);
        o = written_rm(size);
        int_op(0x86 | wide, size, r, o, 0, o.mem && one_in(4) ? 0xf0 : 0);
        return;
    }
    default: {
        unsigned r = target();
        if (kept(RAX)) return;
        if (size == 1) size = 4;
        if (size == 2) b(0x66);
        b(0x40 | (size == 8 ? 8 : 0) | r >> 3);
        b(0x90 | (r & 7));
        return;
    }
    }
}

static void gen_unary(void)
{
    unsigned size = size_of(1), wide = size > 1, k = pick(6);
    struct operand o = written_rm(size);
    uint32_t lock = o.mem && one_in(4) ? 0xf0 : 0;
    switch (k) {
    case 0:
    case 1:
        int_op(0xfe | wide, size, k, o, 0, lock);
        flags_done(F_ARITH & ~F_CF, 0);
        return;
    case 2:
        int_op(0xf6 | wide, size, 2, o, 0, lock);
        return;
    case 3:
        int_op(0xf6 | wide, size, 3, o, 0, lock);
        flags_done(F_ARITH, 0);
        return;
    case 4: {
        unsigned n = size == 8 ? 4 : size;
        int_op(0xf6 | wide, size, pick(2), rm_any(size, 0, 0), n, 0);
        le(number(), n);
        flags_done(F_ARITH, F_AF);
        return;
    }
    default:
        int_op(0x84 | wide, size, any(), rm_any(size, 0, 0), 0, 0);
        flags_done(F_ARITH, F_AF);
        return;
    }
}

static void gen_multiply(void)
{
    unsigned size = size_of(1), wide = size > 1;
    const uint32_t undefined = F_SF | F_ZF | F_AF | F_PF;
    switch (pick(4)) {
    case 0:
        if (kept(RAX) || kept(RDX)) return;
        int_op(0xf6 | wide, size, 4 + pick(2), rm_any(size, 0, 0), 0, 0);
        break;
    case 1:
        size = size_of(0);
        int_op(0x1af, size, target(), rm_any(size, 0, 0), 0, 0);
        break;
    case 2:
        size = size_of(0);
        int_op(0x6b, size, target(), rm_any(size, 0, 0), 1, 0);
        b((unsigned)number() & 0xff);
        break;
    default:
        size = size_of(0);
        int_op(0x69, size, target(), rm_any(size, 0, 0), size == 2 ? 2 : 4, 0);
        le(number(), size == 2 ? 2 : 4);
        break;
    }
    flags_done(F_ARITH, undefined);
}

static void set_register(unsigned r, uint64_t v)
{
    b(0x48 | r >> 3);
    b(0xb8 | (r & 7));
    le(v, 8);
}

static void put_memory(uint64_t at, uint64_t v, unsigned n) { memcpy((void *)at, &v, n); }

static void gen_divide(void)
{
    unsigned size = size_of(1), wide = size > 1, bits = size * 8, d;
    int is_signed = pick(2);
    uint64_t mask = ~0ull >> (64 - bits), v, lo, hi;
    if (kept(RAX) || kept(RDX)) return;
    do {
        v = number() & mask;
        if (one_in(3)) v = (v & 0xff) + 1;
        v &= mask;
    } while (!v);
    if (is_signed) {
        int64_t s = (int64_t)(v << (64 - bits)) >> (64 - bits), q, r;
        uint64_t size_of_v = s < 0 ? -(uint64_t)s : (uint64_t)s;
        q = (int64_t)(number() << (64 - bits)) >> (64 - bits);
        r = (int64_t)(rnd() % size_of_v);
        __int128 n = (__int128)q * s;
        if (n < 0) r = -r;
        else if (!n && pick(2)) r = -r;
        n += r;
        lo = (uint64_t)n & mask;
        hi = (uint64_t)(n >> bits) & mask;
        if (!lo && !hi && r) return;
    } else {
        uint64_t q = number() & mask, r = rnd() % v;
        unsigned __int128 n = (unsigned __int128)q * v + r;
        lo = (uint64_t)n & mask;
        hi = (uint64_t)(n >> bits) & mask;
    }
    if (is_signed) {
        /* the quotient must fit */
        __int128 n = (__int128)((unsigned __int128)hi << bits | lo) << (128 - 2 * bits) >> (128 - 2 * bits);
        int64_t s = (int64_t)(v << (64 - bits)) >> (64 - bits);
        __int128 q = n / s;
        if (q != (int64_t)((uint64_t)q << (64 - bits)) >> (64 - bits)) return;
    }
    if (size == 1) {
        set_register(RAX, (rnd() & ~0xffffull) | hi << 8 | lo);
    } else {
        set_register(RAX, size == 8 ? lo : (rnd() & ~mask) | lo);
        set_register(RDX, size == 8 ? hi : (rnd() & ~mask) | hi);
    }
    if (pick(2)) {
        if (m.sequence) return;
        m.kept |= 1u << RAX | 1u << RDX;
        struct operand o = memory(size, 1);
        put_memory(o.at, v, size);
        int_op(0xf6 | wide, size, 6 + is_signed, o, 0, 0);
    } else {
        do d = target(); while (d < 8);
        set_register(d, size == 8 ? v : (rnd() & ~mask) | v);
        int_op(0xf6 | wide, size, 6 + is_signed, reg(d), 0, 0);
    }
    flags_done(0, F_ARITH);
}

static void gen_shift(void)
{
    unsigned size = size_of(1), wide = size > 1, k = pick(7), form = pick(3), count = 1, limit = size == 8 ? 63 : 31;
    if (k == 6) k = 7;
    if ((k == 2 || k == 3) && (m.undefined & F_CF)) k -= 2;
    struct operand o = written_rm(size);
    if (form == 0) {
        int_op(0xd0 | wide, size, k, o, 0, 0);
    } else if (form == 1) {
        count = pick(2) ? pick(size * 8 + 2) : (unsigned)rnd() & 0xff;
        int_op(0xc0 | wide, size, k, o, 1, 0);
        b(count);
        count &= limit;
    } else {
        int_op(0xd2 | wide, size, k, o, 0, 0);
        count = 999;
    }
    if (!count) return;
    if (k < 4) flags_done(count == 1 ? F_OF | F_CF : 0, count == 1 ? 0 : F_OF);
    else flags_done(count == 999 ? 0 : F_ARITH, F_AF | (count == 1 ? 0 : F_OF) | (count > size * 8 - (k == 7 ? 100 : 0) && k != 7 ? F_CF : 0));
}

static void gen_double_shift(void)
{
    unsigned size = size_of(0), right = pick(2) * 8, count;
    struct operand o = written_rm(size);
    if (pick(2)) {
        count = size == 2 ? pick(17) : (unsigned)rnd() & 0xff;
        int_op(0x1a4 | right, size, any(), o, 1, 0);
        b(count);
        count &= size == 8 ? 63 : 31;
        if (!count) return;
        flags_done(F_ARITH, F_AF | (count == 1 ? 0 : F_OF));
    } else {
        if (size == 2) return;
        int_op(0x1a5 | right, size, any(), o, 0, 0);
        flags_done(0, F_AF | F_OF);
    }
}

static void gen_bit(void)
{
    unsigned size = size_of(0), k = pick(4);
    const uint32_t undefined = F_OF | F_SF | F_AF | F_PF;
    struct operand o;
    switch (pick(5)) {
    case 0:
        o = k ? written_rm(size) : rm_any(size, 0, 0);
        int_op(0x1ba, size, 4 + k, o, 1, k && o.mem && one_in(4) ? 0xf0 : 0);
        b((unsigned)rnd() & 0xff);
        break;
    case 1:
        if (pick(3) || m.sequence) {
            int_op(0x1a3 | k << 3, size, any(), reg(target()), 0, 0);
        } else {
            unsigned r = target();
            o = memory_at(SCRATCH + 0x800);
            if (r == o.base || r == o.index) return;
            in_state.r[r] = (uint64_t)((int64_t)rnd() >> pick(4)) % 0x3000 - 0x1800;
            if (size != 8) in_state.r[r] = (in_state.r[r] & (size == 4 ? 0xffffffff : 0xffff)) | (size == 4 ? rnd() << 32 : rnd() << 16);
            int_op(0x1a3 | k << 3, size, r, o, 0, k && one_in(4) ? 0xf0 : 0);
        }
        break;
    case 2:
        int_op(0x1bc | pick(2), size, target(), rm_any(size, 0, 0), 0, 0);
        flags_done(F_ARITH, F_ARITH & ~F_ZF);
        return;
    case 3:
        int_op(0x1b8, size, target(), rm_any(size, 0, 0), 0, 0xf3);
        flags_done(F_ARITH, 0);
        return;
    default: {
        unsigned r = target(), w = pick(2);
        b(0x40 | w << 3 | r >> 3);
        b(0x0f);
        b(0xc8 | (r & 7));
        return;
    }
    }
    flags_done(F_CF, undefined);
}

static uint32_t condition_reads(unsigned cc)
{
    static const uint32_t reads[8] = {F_OF, F_CF, F_ZF, F_CF | F_ZF, F_SF, F_PF, F_SF | F_OF, F_SF | F_OF | F_ZF};
    return reads[cc >> 1];
}

static int condition(unsigned *cc)
{
    for (unsigned k = 0; k < 8; ++k) {
        *cc = pick(16);
        if (!(m.undefined & condition_reads(*cc))) return 1;
    }
    return 0;
}

static void gen_condition(void)
{
    unsigned cc, size = size_of(0);
    if (!condition(&cc)) return;
    switch (pick(3)) {
    case 0:
        encode(0, 0, 0x190 | cc, pick(8), pick(4) ? reg(byte_target(1)) : memory(1, 1), 2, 0);
        return;
    case 1:
        int_op(0x140 | cc, size, target(), rm_any(size, 0, 0), 0, 0);
        return;
    default: {
        /* a jump over a move */
        unsigned r = target();
        if (pick(2)) {
            b(0x70 | cc);
            b(10);
        } else {
            b(0x0f);
            b(0x80 | cc);
            le(10, 4);
        }
        set_register(r, rnd());
        return;
    }
    }
}

static void gen_flags(void)
{
    static const uint8_t ops[] = {0xf5, 0xf8, 0xf9};
    switch (pick(5)) {
    case 0: {
        unsigned op = ops[pick(3)];
        if (op == 0xf5 && (m.undefined & F_CF)) return;
        b(op);
        if (op != 0xf5) flags_done(F_CF, 0);
        return;
    }
    case 1:
        if ((m.undefined & (F_ARITH & ~F_OF)) || kept(RAX)) return;
        b(0x9f);
        return;
    case 2:
        b(0x9e);
        flags_done(F_ARITH & ~F_OF, 0);
        return;
    case 3: {
        static const uint8_t prefixes[] = {0, 0x66, 0x48};
        unsigned p = prefixes[pick(3)];
        if (kept(RAX) || kept(RDX)) return;
        if (p) b(p);
        b(0x98 | pick(2));
        return;
    }
    default:
        if (m.sequence) return;
        b(pick(2) ? 0xfc : 0xfd);
        return;
    }
}

static void gen_carry_chain(void)
{
    unsigned size = size_of(0), k = pick(2) ? 2 : 3, n = 2 + pick(3);
    for (unsigned j = 0; j < n; ++j) int_op((j ? k : k == 2 ? 0 : 5) << 3 | 3, size, target(), reg(any()), 0, 0);
    flags_done(F_ARITH, 0);
}

static void gen_exchange(void)
{
    unsigned size = size_of(1), wide = size > 1, r;
    struct operand o;
    switch (pick(4)) {
    case 0:
        r = byte_target(size);
        o = written_rm(size);
        int_op(0x1c0 | wide, size, r, o, 0, o.mem && pick(2) ? 0xf0 : 0);
        flags_done(F_ARITH, 0);
        return;
    case 1:
    case 2:
        if (kept(RAX)) return;
        if (!m.sequence) m.kept |= 1u << RAX;
        o = written_rm(size);
        if (pick(2) && !m.sequence) {
            if (o.mem) memcpy(&in_state.r[RAX], (void *)o.at, size);
            else if (o.rm > 7 || size > 1) in_state.r[o.rm] = in_state.r[RAX];
        }
        int_op(0x1b0 | wide, size, any(), o, 0, o.mem && pick(2) ? 0xf0 : 0);
        if (size == 4) {
            /* the processor changes the upper half only with the lower one, Rosetta clears it always */
            b(0x89), b(0xc0);
            if (!o.mem) int_op(0x89, 4, o.rm, o, 0, 0);
        }
        /* Rosetta gives the other flags of destination - accumulator */
        flags_done(F_ARITH, F_ARITH & ~F_ZF);
        return;
    default: {
        int two = pick(2);
        if (m.sequence || kept(RAX) || kept(RDX)) return;
        m.kept |= 1u << RAX | 1u << RDX | 1u << RBX | 1u << RCX;
        o = memory(two ? 16 : 8, two ? 16 : 1);
        if (pick(2)) {
            uint64_t v[2];
            memcpy(v, (void *)o.at, 16);
            in_state.r[RAX] = two ? v[0] : (uint32_t)v[0] | rnd() << 32;
            in_state.r[RDX] = two ? v[1] : v[0] >> 32 | rnd() << 32;
        }
        encode(pick(2) ? 0xf0 : 0, two, 0x1c7, 1, o, 0, 0);
        return;
    }
    }
}

static void gen_stack(void)
{
    unsigned r = target();
    switch (pick(9)) {
    case 0:
        if (one_in(4)) b(0x66);
        r = any();
        if (r > 7) b(0x41);
        b(0x50 | (r & 7));
        return;
    case 1:
        if (one_in(4)) b(0x66);
        if (r > 7) b(0x41);
        b(0x58 | (r & 7));
        return;
    case 2:
        if (one_in(4)) {
            b(0x66);
            b(0x68);
            le(rnd(), 2);
        } else if (pick(2)) {
            b(0x68);
            le(number(), 4);
        } else {
            b(0x6a);
            b((unsigned)rnd() & 0xff);
        }
        return;
    case 3:
        encode(one_in(4) ? 0x66 : 0, 0, 0xff, 6, rm_any(8, 0, 0), 0, 0);
        return;
    case 4:
        encode(one_in(4) ? 0x66 : 0, 0, 0x8f, 0, pick(2) ? reg(target()) : memory(8, 1), 0, 0);
        return;
    case 5:
        if (m.undefined) return;
        b(0x9c);
        return;
    case 6:
        /* popfq of something that does not single-step */
        b(0x68);
        le((rnd() & F_ARITH) | 0x202 | (m.sequence ? 0 : rnd() & F_DF), 4);
        b(0x9d);
        m.undefined = 0;
        return;
    case 7:
        if (m.sequence || kept(RBP)) return;
        b(0xc8);
        le(pick(64) * 8, 2);
        b(0);
        if (pick(2)) {
            b(0x50);
            b(0xc9);
        }
        return;
    default:
        /* call over a jump, then return */
        b(0xe8);
        le(2, 4);
        b(0xeb);
        b(pick(2) ? 1 : 3);
        if (m.p[-1] == 1) {
            b(0xc3);
        } else {
            b(0xc2);
            le(pick(4) * 8, 2);
        }
        return;
    }
}

static void gen_branch(void)
{
    unsigned r = target();
    switch (pick(4)) {
    case 0:
        b(0xeb);
        b(10);
        break;
    case 1:
        b(0xe9);
        le(10, 4);
        break;
    case 2: {
        unsigned op = 0xe0 + pick(4);
        if (kept(RCX) || (op < 0xe2 && (m.undefined & F_ZF))) return;
        if (pick(2)) set_register(RCX, pick(3));
        if (one_in(4)) b(0x67);
        b(op);
        b(10);
        break;
    }
    default: {
        unsigned j = target();
        uint8_t *at = m.p + 2;
        set_register(j, 0);
        if (j > 7) b(0x41);
        b(0xff);
        b(0xe0 | (j & 7));
        set_register(r, rnd());
        uint64_t to = (uint64_t)m.p;
        memcpy(at, &to, 8);
        return;
    }
    }
    set_register(r, rnd());
}

static void gen_string(void)
{
    static const uint8_t ops[] = {0xa4, 0xa6, 0xaa, 0xac, 0xae};
    unsigned op = ops[pick(5)], size = size_of(1), rep = pick(4);
    unsigned count = one_in(4) ? pick(200 / size) : pick(12);
    if (m.sequence || m.kept) return;
    int down = one_in(4);
    in_state.flags = (in_state.flags & ~(uint64_t)F_DF) | (down ? F_DF : 0);
    in_state.r[RCX] = count;
    in_state.r[RSI] = SCRATCH + 0x800 + pick(0x700);
    in_state.r[RDI] = one_in(3) ? in_state.r[RSI] + pick(40) - 20 : SCRATCH + 0x800 + pick(0x700);
    m.kept = 1u << RCX | 1u << RSI | 1u << RDI | 1u << RAX;
    if (op == 0xa6 && pick(2)) memcpy((void *)in_state.r[RDI], (void *)in_state.r[RSI], pick(count + 1) * size);
    if (op == 0xae && pick(2)) in_state.r[RAX] = 0;
    if (op == 0xae && rep == 1) for (unsigned k = 0; k < count * size; ++k) if (pick(8)) ((uint8_t *)in_state.r[RDI])[k] = (uint8_t)in_state.r[RAX];
    if (size == 2) b(0x66);
    if (rep == 1) b(0xf3);
    if (rep == 2) b(0xf2);
    if (size == 8) b(0x48);
    b(op | (size > 1));
}

static void gen_table_look_up(void)
{
    if (m.sequence || m.kept) return;
    in_state.r[RBX] = SCRATCH + pick(0x1000);
    m.kept = 1u << RBX | 1u << RAX;
    b(0xd7);
}

static void gen_absolute(void)
{
    unsigned size = size_of(1);
    if (kept(RAX)) return;
    if (size == 2) b(0x66);
    if (size == 8) b(0x48);
    b(0xa0 | (size > 1) | pick(2) << 1);
    le(place(size, 1), 8);
}

typedef void generator(void);

static void int_one(void)
{
    static generator *const all[] = {
        gen_alu, gen_alu, gen_alu, gen_alu, gen_move, gen_move, gen_move, gen_unary, gen_unary, gen_multiply, gen_divide,
        gen_shift, gen_shift, gen_shift, gen_double_shift, gen_bit, gen_bit, gen_condition, gen_condition, gen_flags,
        gen_carry_chain, gen_exchange, gen_stack, gen_stack, gen_branch, gen_string, gen_string, gen_table_look_up, gen_absolute,
    };
    uint8_t *was = m.p;
    for (unsigned k = 0; k < 20 && m.p == was; ++k) all[pick(sizeof(all) / sizeof(all[0]))]();
}

static void gen_int(void) { int_one(); }

static void gen_int_sequence(void)
{
    unsigned n = 2 + pick(7);
    begin_sequence();
    while (n--) int_one();
}

/* SSE */
static uint32_t single(void)
{
    static const uint32_t some[] = {0x7fc00000, 0xffc00000, 0x7f800000, 0xff800000, 0x00000001, 0x80000000, 0x3f800000, 0x4f000000,
                                    0xcf000000, 0x7f7fffff, 0x00800000, 0x3effffff, 0x7f800001, 0xffa00000, 0x7fc12345, 0x007fffff,
                                    0x3f000000, 0x3fc00000, 0x40200000, 0x4effffff, 0x5effffff, 0x5f000000, 0xdf000000, 0};
    switch (pick(5)) {
    case 0: return some[pick(24)];
    case 1: return pick(2) << 31 | (117 + pick(24)) << 23 | ((uint32_t)rnd() & 0x7fffff);
    case 2: return pick(2) << 31 | (120 + pick(40)) << 23 | ((uint32_t)rnd() & 0x7fffff & ~0u << pick(23));
    default: return (uint32_t)rnd();
    }
}

static uint64_t two_singles(void) { return single() | (uint64_t)single() << 32; }

static uint64_t twice(void)
{
    static const uint64_t some[] = {0x7ff8000000000000, 0xfff8000000000000, 0x7ff0000000000000, 0xfff0000000000000, 1, 0x8000000000000000,
                                    0x3ff0000000000000, 0x41e0000000000000, 0xc1e0000000000000, 0x41dfffffffc00000, 0x43e0000000000000,
                                    0xc3e0000000000000, 0x7fefffffffffffff, 0x0010000000000000, 0x3fdfffffffffffff, 0x7ff0000000000001,
                                    0xfff4000000000000, 0x7ff8123456789abc, 0x000fffffffffffff, 0x3fe0000000000000, 0x3ff8000000000000,
                                    0x4004000000000000, 0x41e0000000200000, 0, 0xc1e0000000100000, 0x47efffffe0000000, 0x380fffffffffffff};
    switch (pick(5)) {
    case 0: return some[pick(27)];
    case 1: return (uint64_t)pick(2) << 63 | (uint64_t)(1013 + pick(24)) << 52 | rnd() >> 12;
    case 2: return (uint64_t)pick(2) << 63 | (uint64_t)(1016 + pick(72)) << 52 | (rnd() >> 12 & ~0ull << pick(52));
    case 3: return (uint64_t)pick(2) << 63 | (uint64_t)(870 + pick(290)) << 52 | rnd() >> 12;
    default: return rnd();
    }
}

/* what a lane holds: i integers, s singles, d doubles */
static uint64_t lanes(char kind)
{
    return kind == 's' ? two_singles() : kind == 'd' ? twice() : pick(3) ? rnd() : number();
}

enum { IMM = 1, MEM_ONLY = 2, REG_ONLY = 4, TO_GPR = 8, FROM_GPR = 16, ANY_ALIGN = 32, W = 64, STORE = 128, FLAGS = 256, MMX_TOO = 512, NO_66 = 1024,
       TO_MM = 2048, FROM_MM = 4096, ROUND = 8192, APPROX = 16384, XMM0 = 32768 };

struct vector_op {
    uint8_t prefix;
    uint16_t op;
    uint8_t size; /* of a memory operand */
    char kind;
    uint32_t how;
};

static const struct vector_op basic[] = {
#define FOUR(o, h) {0, 0x100 | o, 16, 's', h}, {0x66, 0x100 | o, 16, 'd', h}, {0xf3, 0x100 | o, 4, 's', h}, {0xf2, 0x100 | o, 8, 'd', h}
    FOUR(0x51, 0), FOUR(0x58, 0), FOUR(0x59, 0), FOUR(0x5c, 0), FOUR(0x5d, 0), FOUR(0x5e, 0), FOUR(0x5f, 0), FOUR(0xc2, IMM),
    {0, 0x152, 16, 's', APPROX}, {0xf3, 0x152, 4, 's', APPROX}, {0, 0x153, 16, 's', APPROX}, {0xf3, 0x153, 4, 's', APPROX},
    {0, 0x110, 16, 's', ANY_ALIGN}, {0x66, 0x110, 16, 'd', ANY_ALIGN}, {0xf3, 0x110, 4, 's', 0}, {0xf2, 0x110, 8, 'd', 0},
    {0, 0x111, 16, 's', ANY_ALIGN | STORE}, {0x66, 0x111, 16, 'd', ANY_ALIGN | STORE}, {0xf3, 0x111, 4, 's', STORE}, {0xf2, 0x111, 8, 'd', STORE},
    {0, 0x112, 8, 's', 0}, {0x66, 0x112, 8, 'd', MEM_ONLY}, {0, 0x113, 8, 's', STORE | MEM_ONLY}, {0x66, 0x113, 8, 'd', STORE | MEM_ONLY},
    {0, 0x114, 16, 's', 0}, {0x66, 0x114, 16, 'd', 0}, {0, 0x115, 16, 's', 0}, {0x66, 0x115, 16, 'd', 0},
    {0, 0x116, 8, 's', 0}, {0x66, 0x116, 8, 'd', MEM_ONLY}, {0, 0x117, 8, 's', STORE | MEM_ONLY}, {0x66, 0x117, 8, 'd', STORE | MEM_ONLY},
    {0, 0x128, 16, 's', 0}, {0x66, 0x128, 16, 'd', 0}, {0, 0x129, 16, 's', STORE}, {0x66, 0x129, 16, 'd', STORE},
    {0xf3, 0x12a, 8, 'i', FROM_GPR | W}, {0xf2, 0x12a, 8, 'i', FROM_GPR | W}, {0xf3, 0x12a, 4, 'i', FROM_GPR}, {0xf2, 0x12a, 4, 'i', FROM_GPR},
    {0, 0x12b, 16, 's', STORE | MEM_ONLY}, {0x66, 0x12b, 16, 'd', STORE | MEM_ONLY},
    {0xf3, 0x12c, 4, 's', TO_GPR}, {0xf2, 0x12c, 8, 'd', TO_GPR}, {0xf3, 0x12c, 4, 's', TO_GPR | W}, {0xf2, 0x12c, 8, 'd', TO_GPR | W},
    {0xf3, 0x12d, 4, 's', TO_GPR}, {0xf2, 0x12d, 8, 'd', TO_GPR}, {0xf3, 0x12d, 4, 's', TO_GPR | W}, {0xf2, 0x12d, 8, 'd', TO_GPR | W},
    {0, 0x12e, 4, 's', FLAGS}, {0x66, 0x12e, 8, 'd', FLAGS}, {0, 0x12f, 4, 's', FLAGS}, {0x66, 0x12f, 8, 'd', FLAGS},
    {0, 0x150, 16, 's', TO_GPR | REG_ONLY}, {0x66, 0x150, 16, 'd', TO_GPR | REG_ONLY},
    {0, 0x154, 16, 's', 0}, {0x66, 0x154, 16, 'd', 0}, {0, 0x155, 16, 's', 0}, {0x66, 0x155, 16, 'd', 0},
    {0, 0x156, 16, 's', 0}, {0x66, 0x156, 16, 'd', 0}, {0, 0x157, 16, 's', 0}, {0x66, 0x157, 16, 'd', 0},
    {0, 0x15a, 8, 's', 0}, {0x66, 0x15a, 16, 'd', 0}, {0xf3, 0x15a, 4, 's', 0}, {0xf2, 0x15a, 8, 'd', 0},
    {0, 0x15b, 16, 'i', 0}, {0x66, 0x15b, 16, 's', 0}, {0xf3, 0x15b, 16, 's', 0},
    {0x66, 0x16e, 4, 'i', FROM_GPR}, {0x66, 0x16e, 8, 'i', FROM_GPR | W}, {0x66, 0x17e, 4, 'i', TO_GPR | STORE}, {0x66, 0x17e, 8, 'i', TO_GPR | STORE | W},
    {0x66, 0x16f, 16, 'i', 0}, {0xf3, 0x16f, 16, 'i', ANY_ALIGN}, {0x66, 0x17f, 16, 'i', STORE}, {0xf3, 0x17f, 16, 'i', STORE | ANY_ALIGN},
    {0x66, 0x170, 16, 'i', IMM}, {0xf2, 0x170, 16, 'i', IMM}, {0xf3, 0x170, 16, 'i', IMM},
    {0xf3, 0x17e, 8, 'i', 0}, {0x66, 0x1d6, 8, 'i', STORE}, {0x66, 0x1d7, 16, 'i', TO_GPR | REG_ONLY}, {0x66, 0x1e7, 16, 'i', STORE | MEM_ONLY},
    {0x66, 0x1c4, 2, 'i', FROM_GPR | IMM}, {0x66, 0x1c5, 2, 'i', TO_GPR | IMM | REG_ONLY}, {0, 0x1c6, 16, 's', IMM}, {0x66, 0x1c6, 16, 'd', IMM},
    {0xf3, 0x1e6, 8, 'i', 0}, {0xf2, 0x1e6, 16, 'd', 0}, {0x66, 0x1e6, 16, 'd', 0},
    {0, 0x1c3, 4, 'i', FROM_GPR | STORE | MEM_ONLY}, {0, 0x1c3, 8, 'i', FROM_GPR | STORE | MEM_ONLY | W},
};

static const uint8_t integer_ops[] = {
    0x60, 0x61, 0x62, 0x63, 0x64, 0x65, 0x66, 0x67, 0x68, 0x69, 0x6a, 0x6b, 0x6c, 0x6d, 0x74, 0x75, 0x76, 0xd1, 0xd2, 0xd3, 0xd4, 0xd5, 0xd8,
    0xd9, 0xda, 0xdb, 0xdc, 0xdd, 0xde, 0xdf, 0xe0, 0xe1, 0xe2, 0xe3, 0xe4, 0xe5, 0xe8, 0xe9, 0xea, 0xeb, 0xec, 0xed, 0xee, 0xef, 0xf1, 0xf2,
    0xf3, 0xf4, 0xf5, 0xf6, 0xf8, 0xf9, 0xfa, 0xfb, 0xfc, 0xfd, 0xfe,
};

static const struct vector_op later[] = {
    {0x66, 0x17c, 16, 'd', 0}, {0xf2, 0x17c, 16, 's', 0}, {0x66, 0x17d, 16, 'd', 0}, {0xf2, 0x17d, 16, 's', 0},
    {0x66, 0x1d0, 16, 'd', 0}, {0xf2, 0x1d0, 16, 's', 0}, {0xf2, 0x112, 8, 'd', 0}, {0xf3, 0x112, 16, 's', 0}, {0xf3, 0x116, 16, 's', 0},
    {0xf2, 0x1f0, 16, 'i', MEM_ONLY | ANY_ALIGN},
#define THREE(o) {0x66, 0x200 | o, 16, 'i', MMX_TOO}
    THREE(0), THREE(1), THREE(2), THREE(3), THREE(4), THREE(5), THREE(6), THREE(7), THREE(8), THREE(9), THREE(10), THREE(11),
    THREE(0x1c), THREE(0x1d), THREE(0x1e), {0x66, 0x30f, 16, 'i', IMM | MMX_TOO},
    {0x66, 0x210, 16, 'i', XMM0}, {0x66, 0x214, 16, 's', XMM0}, {0x66, 0x215, 16, 'd', XMM0}, {0x66, 0x217, 16, 'i', FLAGS},
    {0x66, 0x220, 8, 'i', 0}, {0x66, 0x221, 4, 'i', 0}, {0x66, 0x222, 2, 'i', 0}, {0x66, 0x223, 8, 'i', 0}, {0x66, 0x224, 4, 'i', 0}, {0x66, 0x225, 8, 'i', 0},
    {0x66, 0x230, 8, 'i', 0}, {0x66, 0x231, 4, 'i', 0}, {0x66, 0x232, 2, 'i', 0}, {0x66, 0x233, 8, 'i', 0}, {0x66, 0x234, 4, 'i', 0}, {0x66, 0x235, 8, 'i', 0},
    {0x66, 0x228, 16, 'i', 0}, {0x66, 0x229, 16, 'i', 0}, {0x66, 0x22a, 16, 'i', MEM_ONLY}, {0x66, 0x22b, 16, 'i', 0}, {0x66, 0x237, 16, 'i', 0},
    {0x66, 0x238, 16, 'i', 0}, {0x66, 0x239, 16, 'i', 0}, {0x66, 0x23a, 16, 'i', 0}, {0x66, 0x23b, 16, 'i', 0}, {0x66, 0x23c, 16, 'i', 0},
    {0x66, 0x23d, 16, 'i', 0}, {0x66, 0x23e, 16, 'i', 0}, {0x66, 0x23f, 16, 'i', 0}, {0x66, 0x240, 16, 'i', 0}, {0x66, 0x241, 16, 'i', 0},
    {0x66, 0x308, 16, 's', IMM | ROUND}, {0x66, 0x309, 16, 'd', IMM | ROUND}, {0x66, 0x30a, 4, 's', IMM | ROUND}, {0x66, 0x30b, 8, 'd', IMM | ROUND},
    {0x66, 0x30c, 16, 's', IMM}, {0x66, 0x30d, 16, 'd', IMM}, {0x66, 0x30e, 16, 'i', IMM},
    {0x66, 0x314, 1, 'i', IMM | TO_GPR | STORE}, {0x66, 0x315, 2, 'i', IMM | TO_GPR | STORE}, {0x66, 0x316, 4, 'i', IMM | TO_GPR | STORE},
    {0x66, 0x316, 8, 'i', IMM | TO_GPR | STORE | W}, {0x66, 0x317, 4, 'i', IMM | TO_GPR | STORE},
    {0x66, 0x320, 1, 'i', IMM | FROM_GPR}, {0x66, 0x321, 4, 's', IMM}, {0x66, 0x322, 4, 'i', IMM | FROM_GPR}, {0x66, 0x322, 8, 'i', IMM | FROM_GPR | W},
    {0x66, 0x340, 16, 's', IMM}, {0x66, 0x341, 16, 'd', IMM}, {0x66, 0x342, 16, 'i', IMM},
};

static void set_xmm(unsigned x, char kind)
{
    uint64_t v[2] = {lanes(kind), lanes(kind)};
    memcpy(in_state.fx + 160 + 16 * x, v, 16);
}

static unsigned vector_op(const struct vector_op *op)
{
    unsigned r = op->how & TO_GPR ? target() : pick(16), rm = op->how & TO_GPR ? pick(16) : pick(16);
    struct operand o;
    if (op->how & STORE && op->how & TO_GPR) r = pick(16);
    if (!m.sequence && !(op->how & TO_GPR && !(op->how & STORE))) set_xmm(r, op->kind);
    if (op->how & MEM_ONLY || (!(op->how & REG_ONLY) && pick(5) < 2)) {
        o = memory(op->size, op->size == 16 && !(op->how & ANY_ALIGN) ? 16 : 1);
        if (!(op->how & STORE) && !m.sequence) {
            uint64_t v[2] = {lanes(op->kind), lanes(op->kind)};
            memcpy((void *)o.at, v, op->size);
        }
    } else {
        if (op->how & TO_GPR && op->how & STORE) rm = target();
        else if (op->how & FROM_GPR) rm = any();
        else if (!m.sequence) set_xmm(rm, op->kind);
        o = reg(rm);
    }
    if (op->how & FROM_GPR && op->how & STORE) r = any();
    encode(op->prefix, op->how & W, op->op, r, o, 0, op->how & IMM ? 1 : 0);
    if (op->how & IMM) b(op->op == 0x1c2 ? pick(8) : op->how & ROUND ? pick(16) : (unsigned)rnd() & 0xff);
    if (op->how & FLAGS) flags_done(F_ARITH, op->op == 0x217 ? F_ARITH & ~(F_ZF | F_CF) : 0);
    return r;
}

static void vector_integer(void)
{
    struct vector_op op = {0x66, (uint16_t)(0x100 | integer_ops[pick(sizeof(integer_ops))]), 16, 'i', 0};
    unsigned r = vector_op(&op), k = op.op & 0xff;
    if (((k >= 0xd1 && k <= 0xd3) || k == 0xe1 || k == 0xe2 || (k >= 0xf1 && k <= 0xf3)) && !m.sequence && pick(4)) {
        /* small counts */
        uint8_t *x = in_state.fx + 160 + 16 * (m.p[-1] & 7);
        if (m.p[-1] >= 0xc0 && (x - in_state.fx - 160) / 16 != r) memset(x, 0, 16), x[0] = (uint8_t)pick(70);
    }
}

static void vector_shift(void)
{
    unsigned op = pick(3), g = op == 2 ? (unsigned[]){2, 3, 6, 7}[pick(4)] : (unsigned[]){2, 4, 6}[pick(3)];
    encode(0x66, 0, 0x171 + op, g, reg(pick(16)), 0, 1);
    b(pick(2) ? pick(70) : (unsigned)rnd() & 0xff);
}

static void gen_sse(void)
{
    unsigned k = pick(8);
    if (k < 5) vector_op(&basic[pick(sizeof(basic) / sizeof(basic[0]))]);
    else if (k < 7) vector_integer();
    else vector_shift();
}

static void gen_sse_later(void)
{
    if (one_in(8)) {
        unsigned size = size_of(1);
        encode(size == 2 ? 0xf266 : 0xf2, size == 8, 0x2f0 | (size > 1), target(), rm_any(size, 0, 0), size == 1 ? 2 : 0, 0);
        return;
    }
    vector_op(&later[pick(sizeof(later) / sizeof(later[0]))]);
}

static void gen_string_compare(void)
{
    static const uint16_t letters[] = {0x41, 0x42, 0x43, 0x61, 0x7a, 1, 0x7f, 0x80, 0xff, 0x30, 0x4142, 0x7fff, 0x8000, 0xffff, 0x100, 0x8080};
    static const uint64_t lengths[] = {0, 1, 2, 3, 5, 7, 8, 9, 15, 16, 17, 100, ~0ull, ~7ull, ~15ull, 0xffffffffull, 0x80000000ull, 1ull << 63, 0x100000003ull};
    unsigned imm = (unsigned)rnd() & 0x7f, words = imm & 1, n = words ? 8 : 16, x = pick(16), y = pick(16), op = 0x360 + pick(4), w = pick(2);
    uint8_t s[2][16];
    for (unsigned v = 0; v < 2; ++v)
        for (unsigned k = 0; k < n; ++k) {
            uint16_t c = one_in(8) ? 0 : letters[pick(words ? 16 : 10)];
            memcpy(s[v] + k * (words + 1), &c, words + 1);
        }
    if (one_in(3)) {
        unsigned at = pick(n), len = 1 + pick(4);
        for (unsigned k = 0; k < len && at + k < n; ++k) memcpy(s[1] + (at + k) * (words + 1), s[0] + k * (words + 1), words + 1);
    }
    m.kept |= 1u << RAX | 1u << RDX | 1u << RCX;
    struct operand o = pick(2) ? memory(16, 1) : reg(y);
    memcpy(in_state.fx + 160 + 16 * x, s[0], 16);
    memcpy(o.mem ? (void *)o.at : in_state.fx + 160 + 16 * y, s[1], 16);
    in_state.r[RAX] = pick(2) ? lengths[pick(19)] : pick(n + 1);
    in_state.r[RDX] = pick(2) ? lengths[pick(19)] : pick(n + 1);
    encode(0x66, w && op < 0x362, op, x, o, 0, 1);
    b(imm);
    flags_done(F_ARITH, 0);
}

static void gen_sse_sequence(void)
{
    unsigned n = 2 + pick(6), cc;
    begin_sequence();
    while (n--) {
        switch (pick(8)) {
        case 0: int_one(); break;
        case 1: gen_sse_later(); break;
        case 2: if (condition(&cc)) gen_condition(); break;
        default: gen_sse(); break;
        }
    }
}

/* MXCSR's modes, on values near the smallest normal ones */
static uint64_t small(char kind, int *pair, uint64_t *other)
{
    *pair = 0;
    if (kind == 's') {
        uint32_t v[2];
        for (int k = 0; k < 2; ++k) {
            uint32_t s = pick(2) << 31;
            switch (pick(6)) {
            case 0: v[k] = s | (uint32_t)(1 + pick(0x7fffff)); break;
            case 1: v[k] = s | (0x800000 - 8 + pick(16)); break;
            case 2: v[k] = s | (1 + pick(24)) << 23 | ((uint32_t)rnd() & 0x7fffff); break;
            case 3: v[k] = s | (103 + pick(24)) << 23 | ((uint32_t)rnd() & 0x7fffff); break;
            default: v[k] = single(); break;
            }
        }
        return v[0] | (uint64_t)v[1] << 32;
    }
    if (kind == 'd') {
        uint64_t s = (uint64_t)pick(2) << 63, f = rnd() >> 12;
        switch (pick(6)) {
        case 0: return s | (f + 1);
        case 1: return s | (0x10000000000000ull - 8 + pick(16));
        case 2: return s | (uint64_t)(1 + pick(40)) << 52 | f;
        case 3: return s | (uint64_t)(970 + pick(54)) << 52 | f;
        case 4: return s | (uint64_t)(873 + pick(25)) << 52 | f;
        }
        return twice();
    }
    return pick(2) ? number() : rnd();
}

static void gen_mxcsr(void)
{
    static const uint32_t modes[] = {0x9fc0, 0x9fc0, 0x9f80, 0x1fc0, 0x1f80, 0x3f80, 0x5f80, 0x7f80, 0xbfc0, 0xdfc0, 0xffc0};
    uint32_t mode = modes[pick(11)];
    const struct vector_op *op;
    int unused;
    do op = pick(4) ? &basic[pick(sizeof(basic) / sizeof(basic[0]))] : &later[pick(sizeof(later) / sizeof(later[0]))]; while (op->kind == 'i' && pick(8));
    if (pick(2)) {
        memcpy(in_state.fx + 24, &mode, 4);
    } else {
        uint64_t at = SCRATCH + 0x80;
        put_memory(at, mode, 4);
        encode(0, 0, 0x1ae, 2, (struct operand){.mem = 1, .base = 17, .at = at}, 0, 0);
    }
    m.sequence = m.sequence || op->how & TO_GPR;
    vector_op(op);
    for (unsigned x = 0; x < 16; ++x) {
        uint64_t v[2] = {small(op->kind, &unused, NULL), small(op->kind, &unused, NULL)};
        memcpy(in_state.fx + 160 + 16 * x, v, 16);
    }
    if (one_in(3)) {
        m.sequence = 1;
        m.used_base = m.used_index = -1;
        do op = &basic[pick(sizeof(basic) / sizeof(basic[0]))]; while (op->kind == 'i');
        vector_op(op);
    }
}

/* MMX: the registers lie in the x87's */
static void gen_mmx(void)
{
    unsigned n = 1 + pick(4);
    if (n > 1) begin_sequence();
    /* loaded and stored by the case, for Rosetta keeps them apart from the x87's */
    for (unsigned k = 0; k < 8; ++k) {
        put_memory(SCRATCH + 8 * k, lanes('i'), 8);
        encode(0, 0, 0x16f, k, (struct operand){.mem = 1, .base = 17, .at = SCRATCH + 8 * k}, 0, 0);
    }
    while (n--) {
        unsigned r = pick(8), op;
        switch (pick(12)) {
        case 0:
            op = pick(2);
            encode(0, op, 0x16e, r, rm_any(op ? 8 : 4, 0, 0), 0, 0);
            break;
        case 1:
            op = pick(2);
            encode(0, op, 0x17e, r, pick(2) ? reg(target()) : memory(op ? 8 : 4, 1), 0, 0);
            break;
        case 2:
            encode(0, 0, pick(2) ? 0x16f : 0x17f, r, pick(2) ? reg(pick(8)) : memory(8, 1), 0, 0);
            break;
        case 3:
            encode(0, 0, 0x170, r, pick(2) ? reg(pick(8)) : memory(8, 1), 0, 1);
            b((unsigned)rnd() & 0xff);
            break;
        case 4:
            op = pick(3);
            encode(0, 0, 0x171 + op, op == 2 ? 2 + 4 * pick(2) : 2 + 2 * pick(3), reg(pick(8)), 0, 1);
            b(pick(70));
            break;
        case 5:
            op = pick(2);
            if (op) encode(0, 0, 0x1c5, target(), reg(pick(8)), 0, 1);
            else encode(0, 0, 0x1c4, r, pick(2) ? reg(any()) : memory(2, 1), 0, 1);
            b((unsigned)rnd() & 0xff);
            break;
        case 6:
            encode(0, 0, 0x1d7, target(), reg(pick(8)), 0, 0);
            break;
        case 7:
            encode(pick(2) ? 0xf2 : 0xf3, 0, 0x1d6, pick(8), reg(pick(8)), 0, 0);
            break;
        case 8:
            encode(0, 0, 0x1e7, r, memory(8, 1), 0, 0);
            break;
        case 9:
            do op = pick(12) + (pick(4) ? 0 : 0x1c); while (op > 11 && (op < 0x1c || op > 0x1e));
            encode(0, 0, 0x200 | op, r, pick(2) ? reg(pick(8)) : memory(8, 1), 0, 0);
            break;
        default:
            do op = integer_ops[pick(sizeof(integer_ops))]; while (op == 0x6c || op == 0x6d);
            encode(0, 0, 0x100 | op, r, pick(2) ? reg(pick(8)) : memory(op >= 0x60 && op <= 0x62 ? 4 : 8, 1), 0, 0);
            break;
        }
    }
    for (unsigned k = 0; k < 8; ++k) encode(0, 0, 0x17f, k, (struct operand){.mem = 1, .base = 17, .at = SCRATCH + 8 * k}, 0, 0);
    b(0x0f);
    b(0x77);
}

/* x87 */
static void extended(uint8_t *to)
{
    uint64_t f;
    uint16_t e;
    switch (pick(8)) {
    case 0: {
        static const struct { uint64_t f; uint16_t e; } some[] = {
            {0, 0}, {0, 0x8000}, {1ull << 63, 0x3fff}, {1ull << 63, 0xbfff}, {1ull << 63, 0x7fff}, {1ull << 63, 0xffff}, {3ull << 62, 0x7fff}, {3ull << 62, 0xffff},
            {0x8000000000000001, 0x7fff}, {0xa000000000000000, 0xffff}, {0xc000000000012345, 0x7fff}, {1, 0}, {0x7fffffffffffffff, 0x8000}, {1ull << 63, 1},
            {~0ull, 0x7ffe}, {~0ull, 0xfffe}, {~0ull, 0x3ffe}, {1ull << 63, 0x3ffe}, {3ull << 62, 0x3fff}, {0xc90fdaa22168c235, 0x4000}, {1ull << 63, 0x401e}, {1ull << 63, 0x403e},
        };
        unsigned k = pick(sizeof(some) / sizeof(some[0]));
        f = some[k].f;
        e = some[k].e;
        break;
    }
    case 1: f = rnd() | 1ull << 63; e = (uint16_t)rnd(); if (!(e & 0x7fff)) e |= 1; if ((e & 0x7fff) == 0x7fff) f |= 1ull << 62; break;
    case 2: f = (rnd() | 1ull << 63) & ~0ull << pick(64); e = (uint16_t)(pick(2) << 15 | (0x3fff - 4 + pick(72))); break;
    case 3: f = (rnd() | 1ull << 63) & ~0ull << 11; e = (uint16_t)(pick(2) << 15 | (0x3fff - 1030 + pick(2060))); break;
    default: f = rnd() | 1ull << 63; e = (uint16_t)(pick(2) << 15 | (0x3fff - 10 + pick(20))); break;
    }
    memcpy(to, &f, 8);
    memcpy(to + 8, &e, 2);
}

static void x87_state(void)
{
    static const uint16_t control[] = {0x37f, 0x37f, 0x37f, 0x37f, 0x27f, 0x07f, 0x77f, 0xb7f, 0xf7f, 0x67f, 0xa7f, 0xe7f, 0xc7f, 0x47f};
    unsigned top = pick(8), full = pick(9), tags = 0;
    uint16_t cw = control[pick(14)], sw = (uint16_t)(top << 11);
    for (unsigned k = 0; k < 8; ++k) extended(in_state.fx + 32 + 16 * k);
    for (unsigned k = 0; k < full; ++k) tags |= 1u << ((top + k) & 7);
    memcpy(in_state.fx, &cw, 2);
    memcpy(in_state.fx + 2, &sw, 2);
    in_state.fx[4] = (uint8_t)tags;
    m.depth = (int8_t)full;
}

/* whether an instruction that reads the first registers and then pushes or pops that many finds the stack right */
static int stack_allows(int reads, int change)
{
    if (m.depth < reads || m.depth + change > 8 || m.depth + change < 0) return 0;
    m.depth = (int8_t)(m.depth + change);
    if (change > 0) m.c1 = 1;
    else if (reads) m.c1 = 0;
    return 1;
}

static void x87_memory(unsigned op, unsigned g)
{
    static const uint8_t real[8] = {4, 0, 4, 0, 8, 0, 2, 0};
    unsigned size;
    struct operand o;
    if (!(op & 1)) size = real[op];
    else if (op == 1) size = g < 4 ? 4 : g == 4 || g == 6 ? 28 : 2;
    else if (op == 3) size = g < 4 ? 4 : 10;
    else if (op == 5) size = g < 4 ? 8 : g == 7 ? 2 : 108;
    else size = g < 4 ? 2 : g == 4 || g == 6 ? 10 : 8;
    o = memory_at(place(size > 16 ? 128 : 16, 1));
    if (op == 0 || (op == 1 && g == 0)) put_memory(o.at, single(), 4);
    else if (op == 4 || (op == 5 && g == 0)) put_memory(o.at, twice(), 8);
    else if (op == 3 && g == 5) extended((void *)o.at);
    else if (op == 1 && g == 5) {
        o = memory_at(SCRATCH + 0xf0); /* where nothing is stored */
        put_memory(o.at, 0x37f | pick(4) << 10 | pick(4) << 8, 2);
    }
    else if (op == 7 && g == 4) {
        for (unsigned k = 0; k < 9; ++k) put_memory(o.at + k, pick(10) | pick(10) << 4, 1);
        put_memory(o.at + 9, pick(2) << 7, 1);
    } else if (size <= 8) put_memory(o.at, number(), size);
    encode(0, 0, 0xd8 | op, g, o, 0, 0);
}

struct x87_op { uint8_t op, modrm, reads; int8_t change; }; /* reads 9: st(i) as well */

static void x87_one(void)
{
    static const struct x87_op alone[] = {
        {0xd9, 0xe0, 1, 0}, {0xd9, 0xe1, 1, 0}, {0xd9, 0xe4, 1, 0}, {0xd9, 0xe5, 0, 0}, {0xd9, 0xe8, 0, 1}, {0xd9, 0xe9, 0, 1}, {0xd9, 0xea, 0, 1},
        {0xd9, 0xeb, 0, 1}, {0xd9, 0xec, 0, 1}, {0xd9, 0xed, 0, 1}, {0xd9, 0xee, 0, 1}, {0xd9, 0xf4, 1, 1}, {0xd9, 0xf5, 2, 0}, {0xd9, 0xf8, 2, 0},
        {0xd9, 0xfa, 1, 0}, {0xd9, 0xfc, 1, 0}, {0xd9, 0xfd, 2, 0}, {0xda, 0xe9, 2, -2}, {0xde, 0xd9, 2, -2}, {0xdf, 0xe0, 0, 0}, {0xdb, 0xe2, 0, 0},
        {0x9b, 0x90, 0, 0},
    };
    static const struct x87_op forms[] = {
        {0xd8, 0xc0, 9, 0}, {0xd8, 0xc8, 9, 0}, {0xd8, 0xd0, 9, 0}, {0xd8, 0xd8, 9, -1}, {0xd8, 0xe0, 9, 0}, {0xd8, 0xe8, 9, 0}, {0xd8, 0xf0, 9, 0},
        {0xd8, 0xf8, 9, 0}, {0xd9, 0xc0, 9, 1}, {0xd9, 0xc8, 9, 0}, {0xda, 0xc0, 9, 0}, {0xda, 0xc8, 9, 0}, {0xda, 0xd0, 9, 0}, {0xda, 0xd8, 9, 0},
        {0xdb, 0xc0, 9, 0}, {0xdb, 0xc8, 9, 0}, {0xdb, 0xd0, 9, 0}, {0xdb, 0xd8, 9, 0}, {0xdb, 0xe8, 9, 0}, {0xdb, 0xf0, 9, 0}, {0xdc, 0xc0, 9, 0},
        {0xdc, 0xc8, 9, 0}, {0xdc, 0xe0, 9, 0}, {0xdc, 0xe8, 9, 0}, {0xdc, 0xf0, 9, 0}, {0xdc, 0xf8, 9, 0}, {0xdd, 0xd0, 9, 0}, {0xdd, 0xd8, 9, -1},
        {0xdd, 0xe0, 9, 0}, {0xdd, 0xe8, 9, -1}, {0xde, 0xc0, 9, -1}, {0xde, 0xc8, 9, -1}, {0xde, 0xe0, 9, -1}, {0xde, 0xe8, 9, -1}, {0xde, 0xf0, 9, -1},
        {0xde, 0xf8, 9, -1}, {0xdf, 0xe8, 9, -1}, {0xdf, 0xf0, 9, -1},
    };
    const struct x87_op *op;
    unsigned k, g;
    switch (pick(8)) {
    case 0:
    case 1:
    case 2:
        k = pick(8);
        g = pick(8);
        if (k & 1) {
            /* a load, a store, a store that pops, or neither */
            static const int8_t change[4][8] = {{1, 9, 0, -1, 9, 0, 9, 0}, {1, -1, 0, -1, 9, 1, 9, -1}, {1, -1, 0, -1, 9, 9, 9, 0}, {1, -1, 0, -1, 1, 1, -1, -1}};
            int by = change[k >> 1][g];
            if (by == 9 || (k == 5 && g == 7 && m.c1) || !stack_allows(by == 1 || (g == 5 && k == 1) || g == 7 ? (by < 0) : 1, by)) return;
        } else if (!stack_allows(1, g == 3 ? -1 : 0)) {
            return;
        }
        x87_memory(k, g);
        return;
    case 3:
    case 4:
        op = &alone[pick(sizeof(alone) / sizeof(alone[0]))];
        if ((op->op == 0xdf && (kept(RAX) || m.c1)) || !stack_allows(op->reads, op->change)) return;
        b(op->op);
        if (op->op != 0x9b) b(op->modrm);
        return;
    default:
        op = &forms[pick(sizeof(forms) / sizeof(forms[0]))];
        k = pick(pick(2) ? 2 : 8);
        if ((op->op == 0xda || op->op == 0xdb) && op->modrm < 0xe0 && (m.undefined & (F_CF | F_ZF | F_PF))) return;
        if (!stack_allows((int)k + 1, op->change)) return;
        b(op->op);
        b(op->modrm | k);
        if ((op->op == 0xdb || op->op == 0xdf) && op->modrm >= 0xe8) flags_done(F_ARITH, 0);
        return;
    }
}

static void gen_x87(void)
{
    unsigned n = 1 + pick(5);
    if (n > 1) begin_sequence();
    x87_state();
    while (n--) x87_one();
}

/* fsin and its relatives: one at a time and rounded to nearest, for the test allows the last bit to differ */
static void gen_functions(void)
{
    static const uint8_t ops[] = {0xf0, 0xf1, 0xf2, 0xf3, 0xfb, 0xfe, 0xff};
    x87_state();
    unsigned op = ops[pick(7)];
    in_state.fx[0] = 0x7f;
    in_state.fx[1] = 3;
    in_state.fx[3] = 6 << 3;
    in_state.fx[4] = 0xc0;
    if (pick(8) || op == 0xf0) {
        uint8_t *x = in_state.fx + 32;
        uint64_t f = rnd() | 1ull << 63;
        unsigned e = op == 0xf0 ? 0x3ffe - pick(pick(2) ? 4 : 40) : op == 0xf1 ? 0x3fff - 20 + pick(40) : 0x3fff - 30 + pick(op == 0xf3 ? 60 : 50), s = op == 0xf1 ? 0 : pick(2);
        if (op == 0xf1 && pick(2)) e = 0x3ffe + pick(2);
        uint16_t se = (uint16_t)(s << 15 | e);
        memcpy(x, &f, 8);
        memcpy(x + 8, &se, 2);
        f = rnd() | 1ull << 63;
        se = (uint16_t)(pick(2) << 15 | (0x3fff - 8 + pick(16)));
        memcpy(x + 16, &f, 8);
        memcpy(x + 24, &se, 2);
    }
    b(0xd9);
    b(op);
}

/* what Rosetta stores in another way: the last instruction's place, full tags, reserved bits */
static void forget(uint64_t at, unsigned n)
{
    for (unsigned k; n; at += k, n -= k) {
        k = n >= 4 ? 4 : n >= 2 ? 2 : 1;
        int_op(k == 1 ? 0xc6 : 0xc7, k, 0, (struct operand){.mem = 1, .base = 17, .at = at}, k, 0);
        le(0, k);
    }
}

static void forget_environment(uint64_t at)
{
    forget(at + 2, 2);
    forget(at + 6, 22);
}

/* fnstenv, fldenv, fnsave, frstor, fxsave, fxrstor, maskmovdqu and other rare ones */
static void gen_rare(void)
{
    struct operand o;
    unsigned k = pick(9);
    if (k < 4) x87_state();
    switch (k) {
    case 0:
        o = memory_at(place(128, 1));
        encode(0, 0, 0xd9, 6, o, 0, 0);
        b(0xd9);
        b((unsigned[]){0xe0, 0xe1, 0xe5, 0xf6, 0xf7}[pick(5)]);
        encode(0, 0, 0xd9, 4, o, 0, 0);
        forget_environment(o.at);
        return;
    case 1:
        o = memory_at(place(128, 1));
        encode(0, 0, 0xdd, 6, o, 0, 0);
        encode(0, 0, 0xdd, 4, o, 0, 0);
        forget_environment(o.at);
        return;
    case 2:
        o = memory_at((SCRATCH + 0x200 + pick(0x800)) & ~15ull);
        encode(0, pick(2), 0x1ae, 0, o, 0, 0);
        forget(o.at + 5, 19);
        forget(o.at + 28, 4);
        return;
    case 3:
        o = memory_at((SCRATCH + 0x200 + pick(0x800)) & ~15ull);
        memcpy((void *)o.at, in_state.fx, 512);
        x87_state();
        encode(0, pick(2), 0x1ae, 1, o, 0, 0);
        return;
    case 4:
        if (kept(RDI)) return;
        in_state.r[RDI] = place(16, 1);
        encode(0x66, 0, 0x1f7, pick(16), reg(pick(16)), 0, 0);
        return;
    case 5:
        o = memory(4, 4);
        encode(0, 0, 0x1ae, 3, o, 0, 0);
        return;
    case 6: {
        static const uint32_t nops[] = {0x90, 0x9066, 0x90f3, 0x001f0f, 0x00401f0f, 0x441f0f66, 0xe8ae0f, 0xf0ae0f, 0xf8ae0f, 0x90f2};
        static const uint8_t length[] = {1, 2, 2, 3, 4, 6, 3, 3, 3, 2};
        k = pick(10);
        if (kept(RAX) && k > 2 && k < 6) return;
        le(nops[k], length[k]);
        if (length[k] == 6) m.p[-2] = 0, m.p[-1] = 0;
        int_one();
        return;
    }
    case 7: {
        /* prefixes that mean nothing */
        static const uint8_t useless[] = {0x2e, 0x36, 0x3e, 0x26};
        b(useless[pick(4)]);
        unsigned size = size_of(0);
        int_op(0x03, size, target(), rm_any(size, 0, 0), 0, 0);
        flags_done(F_ARITH, 0);
        return;
    }
    default:
        o = memory(16, 16);
        encode(0, 0, 0x118, pick(4), o, 0, 0);
        encode(0, 0, 0x10d, 1, o, 0, 0);
        encode(0, 0, 0x1ae, 7, o, 0, 0);
        return;
    }
}

static const struct family { const char *name; generator *make; } families[] = {
    {"int", gen_int}, {"intseq", gen_int_sequence}, {"sse", gen_sse}, {"later", gen_sse_later}, {"strings", gen_string_compare},
    {"sseseq", gen_sse_sequence}, {"mxcsr", gen_mxcsr}, {"mmx", gen_mmx}, {"x87", gen_x87}, {"functions", gen_functions}, {"rare", gen_rare},
};

struct made {
    struct state in;
    struct maker how;
    uint8_t *code, *end;
    uint8_t memory[SCRATCH_SIZE];
};

static void make_case(const struct family *f, uint64_t seed, uint64_t index, uint8_t *code, struct made *out)
{
    rng = (seed * 0x9e3779b97f4a7c15ull) ^ (index * 0xd1342543de82ef95ull);
    rnd();
    memset(&in_state, 0, sizeof(in_state));
    for (unsigned k = 0; k < SCRATCH_SIZE; k += 8) {
        uint64_t v = rnd();
        memcpy((uint8_t *)SCRATCH + k, &v, 8);
    }
    for (unsigned k = 0; k < 16; ++k) in_state.r[k] = number();
    in_state.r[RSP] = STACK;
    in_state.flags = (rnd() & F_ARITH) | 0x202;
    in_state.fx[0] = 0x7f;
    in_state.fx[1] = 3;
    in_state.fx[24] = 0x80;
    in_state.fx[25] = 0x1f;
    in_state.fx[28] = 0xff;
    in_state.fx[29] = 0xff;
    for (unsigned x = 0; x < 16; ++x) set_xmm(x, "sdi"[pick(3)]);
    m = (struct maker){.p = code, .used_base = -1, .used_index = -1};
    f->make();
    out->end = m.p;
    b(0xff);
    b(0x25);
    le(0, 4);
    le(EXIT, 8);
    out->in = in_state;
    out->how = m;
    out->code = code;
    memcpy(out->memory, (void *)SCRATCH, SCRATCH_SIZE);
}

static uint32_t fnv(uint32_t h, const void *at, size_t n)
{
    for (const uint8_t *p = at; n--; ++p) h = (h ^ *p) * 16777619u;
    return h;
}

/* what counts of a result: no undefined flag, no last instruction and operand, nothing in an empty register */
static void tidy(const struct made *c)
{
    uint8_t *fx = out_state.fx;
    out_state.flags &= (F_ARITH & ~(uint64_t)c->how.undefined) | F_DF;
    uint16_t sw;
    memcpy(&sw, fx + 2, 2);
    unsigned top = sw >> 11 & 7;
    memset(fx + 5, 0, 19);
    fx[24] &= 0xc0;
    if (c->how.c1) fx[3] &= (uint8_t)~2;
    memset(fx + 28, 0, 4);
    memset(fx + 416, 0, 96);
    for (unsigned k = 0; k < 8; ++k) {
        if (!(fx[4] >> ((top + k) & 7) & 1)) memset(fx + 32 + 16 * k, 0, 16);
        memset(fx + 42 + 16 * k, 0, 6);
    }
}

static void hex(const void *at, size_t n)
{
    for (const uint8_t *p = at; n--; ++p) printf("%02x", *p);
}

static struct made made[CODE_SIZE / CASE_SIZE];

static const char *volatile now_running;
static void crashed(int signal_number, siginfo_t *info, void *context)
{
#if !defined(__x86_64__)
    if (x64_engine_fault(x64_this_thread(), context)) return;
#endif
    char text[200];
    int n = snprintf(text, sizeof(text), "signal %d at %p in %s\n", signal_number, info->si_addr, now_running);
    write(2, text, (size_t)n);
    _exit(3);
}

int main(int argc, char **argv)
{
    if (argc < 6) return 64;
    const struct family *f = NULL;
    for (size_t k = 0; k < sizeof(families) / sizeof(families[0]); ++k) if (!strcmp(argv[2], families[k].name)) f = &families[k];
    if (!f) return 64;
    uint64_t seed = strtoull(argv[3], NULL, 0), first = strtoull(argv[4], NULL, 0), count = strtoull(argv[5], NULL, 0);
    int show = !strcmp(argv[1], "show"), only_code = !strcmp(argv[1], "code");
    if (mmap((void *)BASE, CODE_SIZE, PROT_READ | PROT_WRITE | (EXIT < (1ull << 48) && sizeof(void *) == 8 ?
#if defined(__x86_64__)
             PROT_EXEC
#else
             0
#endif
             : 0), MAP_FIXED | MAP_ANON | MAP_PRIVATE, -1, 0) != (void *)BASE ||
        mmap((void *)DATA, DATA_SIZE, PROT_READ | PROT_WRITE, MAP_FIXED | MAP_ANON | MAP_PRIVATE, -1, 0) != (void *)DATA) {
        perror("mmap");
        return 1;
    }
    struct sigaction action = {.sa_sigaction = crashed, .sa_flags = SA_SIGINFO | SA_ONSTACK};
    static uint8_t other_stack[65536];
    stack_t stack = {.ss_sp = other_stack, .ss_size = sizeof(other_stack)};
    sigaltstack(&stack, NULL);
    for (int s = 1; s < 32; ++s) if (s == SIGSEGV || s == SIGBUS || s == SIGILL || s == SIGFPE || s == SIGTRAP) sigaction(s, &action, NULL);
#if !defined(__x86_64__)
    x64_code(BASE, CODE_SIZE, X64_CODE_WRITABLE);
    x64_this_thread()->rip = X64_RETURN;
    x64_run(x64_this_thread()); /* the engine's part of it */
#endif
    enum { BATCH = CODE_SIZE / CASE_SIZE };
    static uint32_t hashes[BATCH];
    for (uint64_t done = 0; done < count;) {
        unsigned n = count - done < BATCH ? (unsigned)(count - done) : BATCH;
        for (unsigned k = 0; k < n; ++k) make_case(f, seed, first + done + k, (uint8_t *)BASE + k * CASE_SIZE, &made[k]);
        code_ready();
        for (unsigned k = 0; k < n; ++k) {
            const struct made *c = &made[k];
            if (show || only_code) {
                printf("%llu code=", first + done + k);
                hex(c->code, (size_t)(c->end - c->code));
                if (only_code) {
                    printf("\n");
                    continue;
                }
            }
            static char name[64];
            snprintf(name, sizeof(name), "%s %llu %llu", f->name, seed, first + done + k);
            now_running = name;
            in_state = c->in;
            memcpy((void *)SCRATCH, c->memory, SCRATCH_SIZE);
            case_code = (uint64_t)c->code;
            case_run();
            tidy(c);
            uint32_t h = fnv(2166136261u, &out_state, offsetof(struct state, pad));
            h = fnv(h, out_state.fx, 416);
            h = fnv(h, (void *)SCRATCH, SCRATCH_SIZE);
            hashes[k] = h;
            if (!show) continue;
            printf(" hash=%08x", h);
            for (unsigned r = 0; r < 16; ++r) printf(" r%u=%llx>%llx", r, c->in.r[r], out_state.r[r]);
            printf(" flags=%llx>%llx", c->in.flags & 0xcd5, out_state.flags);
            printf(" cw=%02x%02x>%02x%02x sw=%02x%02x>%02x%02x tags=%02x>%02x mxcsr=%02x%02x>%02x%02x", c->in.fx[1], c->in.fx[0], out_state.fx[1], out_state.fx[0],
                   c->in.fx[3], c->in.fx[2], out_state.fx[3], out_state.fx[2], c->in.fx[4], out_state.fx[4], c->in.fx[25], c->in.fx[24], out_state.fx[25], out_state.fx[24]);
            for (unsigned x = 0; x < 24; ++x) {
                const uint64_t *was = (const uint64_t *)(c->in.fx + 32 + 16 * x), *is = (const uint64_t *)(out_state.fx + 32 + 16 * x);
                printf(" %s%u=%0*llx%016llx>%0*llx%016llx", x < 8 ? "st" : "x", x < 8 ? x : x - 8, x < 8 ? 4 : 16, x < 8 ? was[1] & 0xffff : was[1], was[0], x < 8 ? 4 : 16, is[1], is[0]);
            }
            for (unsigned at = 0; at < SCRATCH_SIZE; at += 8) {
                if (memcmp(c->memory + at, (uint8_t *)SCRATCH + at, 8)) {
                    uint64_t v[2];
                    memcpy(&v[0], c->memory + at, 8);
                    memcpy(&v[1], (uint8_t *)SCRATCH + at, 8);
                    printf(" m%x=%llx>%llx", at, v[0], v[1]);
                }
            }
            printf("\n");
        }
        if (!show && !only_code) fwrite(hashes, 4, n, stdout);
        done += n;
    }
    return 0;
}
