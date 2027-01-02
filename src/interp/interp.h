#ifndef S32_INTERP_H
#define S32_INTERP_H

#include <stddef.h>
#include <setjmp.h>
#include <stdint.h>
#include <string.h>

#include "../gmem.h"

enum { R_EAX, R_ECX, R_EDX, R_EBX, R_ESP, R_EBP, R_ESI, R_EDI };
extern uint64_t interp_ldt[8192];
extern uint32_t interp_ldt_count;

enum { S_ES, S_CS, S_SS, S_DS, S_FS, S_GS, S_NONE = 0xff };

#define F_CF 0x0001u
#define F_PF 0x0004u
#define F_AF 0x0010u
#define F_ZF 0x0040u
#define F_SF 0x0080u
#define F_TF 0x0100u
#define F_IF 0x0200u
#define F_DF 0x0400u
#define F_OF 0x0800u
#define F_ID 0x200000u
#define F_ARITH (F_CF | F_PF | F_AF | F_ZF | F_SF | F_OF)

#define PFX_66 0x01
#define PFX_F2 0x02
#define PFX_F3 0x04
#define PFX_LOCK 0x08
#define PFX_67 0x10

enum {
    EXC_DE = 0,
    EXC_DB = 1,
    EXC_OF = 4,
    EXC_BR = 5,
    EXC_UD = 6,
    EXC_NM = 7,
    EXC_GP = 13,
    EXC_PF = 14,
    EXC_MF = 16,
    EXC_XM = 19,
    EXC_HLT = 0x100,
    EXC_INT3 = 0x101,
    EXC_INT = 0x102,
    EXC_STEP = 0x103, /* popf or iret sets the trap flag */
    EXC_X87_SEEN = 0x104, /* the program looks at where its last x87 instruction was */
};

enum {
    LF_NONE = 0,
    LF_ADD,
    LF_ADC,
    LF_SUB,
    LF_SBB,
    LF_LOGIC,
    LF_INC,
    LF_DEC,
    LF_SZP, /* SF, ZF and PF from the result, the other flags as they are in lf_a */
};

typedef union {
    uint8_t b[16];
    int8_t sb[16];
    uint16_t w[8];
    int16_t sw[8];
    uint32_t d[4];
    int32_t sd[4];
    uint64_t q[2];
    int64_t sq[2];
    float f[4];
    double fd[2];
} xmm_t;

struct x87_state {
    double st[8];
    uint8_t top;
    uint8_t empty;
    uint16_t cw;
    uint16_t sw;
    int64_t whole[8]; /* 64-bit integers as fild read them; st only holds 53 bits */
};

#define X87_C0 0x0100u
#define X87_C1 0x0200u
#define X87_C2 0x0400u
#define X87_C3 0x4000u

struct insn {
    uint32_t next;
    uint16_t op;
    uint8_t len;
    uint8_t pfx;
    uint8_t seg;
    uint8_t has_modrm;
    uint8_t modrm;
    uint8_t mod;
    uint8_t reg;
    uint8_t rm;
    uint8_t base;
    uint8_t index;
    uint8_t scale;
    uint8_t imm_size;
    int32_t disp;
    uint32_t imm;
    uint32_t imm2;
};

struct icpu {
    /* rx[8] is always zero: pre-decoded memory operands index it for a missing base or index. */
    union {
        uint32_t r[8];
        uint32_t rx[9];
    };
    uint32_t eip;
    uint32_t eflags;
    /* the last flag-setting instruction: its kind and operand size, result, first operand and carry in (for inc and dec,
       the carry flag they keep); the second operand follows from these */
    union {
        uint32_t lf_word;
        struct {
            uint8_t lf_op, lf_size;
            uint16_t lf_pad;
        };
    };
    uint32_t lf_res;
    uint32_t lf_a;
    uint32_t lf_cin;
    uint32_t x87_ip, x87_data; /* the last x87 instruction, and the last operand of one in memory */
    uint32_t seg_base[6];
    uint16_t seg_sel[6];
    struct x87_state fpu;
    xmm_t xmm[8];
    uint64_t mm[8];
    uint32_t mxcsr;
    uint32_t insn_eip;
    int exc;
    uint32_t exc_addr;
    uint32_t exc_info;
    int stepping;
    sigjmp_buf *fault_jump; /* only while interp_exec_probe runs */
    struct level *level;
    uint64_t steps;
    void *thread;
};

enum { JRAS_SIZE = 512 };

struct jras_entry {
    uint64_t eip;
    void **slot;
};

/* What struct ithread starts with. jras is where a translated call or return reaches it with one add. cur and jit_frame
   are stored one by one just before a callback, and a load that took in both would wait for them, so they are kept
   apart. */
#define ICORE_FIELDS \
    struct icpu cpu; \
    _Alignas(16) struct jras_entry jras[JRAS_SIZE]; \
    struct gthread *owner; \
    uint64_t gen; \
    struct uop *cur; \
    unsigned ras_top; \
    void *jit_frame /* of jit_stub_enter, while translated code runs or waits for a host function */

struct icore {
    ICORE_FIELDS;
};

static inline uint32_t insn_ea(const struct icpu *c, const struct insn *i)
{
    uint32_t address = (uint32_t)i->disp;
    if (i->base != 0xff) address += c->r[i->base];
    if (i->index != 0xff) address += c->r[i->index] << i->scale;
    if (i->seg == S_FS || i->seg == S_GS) address += c->seg_base[i->seg];
    return address;
}

__attribute__((noreturn)) void interp_raise(struct icpu *c, int exception, uint32_t info);

/* setjmp without the signal mask and the pointer mangling */
#if defined(__aarch64__)
typedef uint64_t place[21];
__attribute__((returns_twice)) int place_save(place p);
#else
typedef sigjmp_buf place;
#define place_save(p) sigsetjmp(p, 0)
#endif

/* the general registers, eip and the flags, which icpu starts with */
enum { CPU_WORDS = offsetof(struct icpu, seg_base) / 4 };

/* One run of guest code called by the host, and what the guest that called the host was doing. */
struct level {
    struct level *outer;
    struct icore *thread;
    struct {
        uint32_t cpu[CPU_WORDS];
        uint32_t insn_eip;
        unsigned ras_top;
        uint32_t sp;
        int depth;
        int held;
        struct uop *cur;
        uint64_t gen;
        void *jit_frame;
    } saved;
    uint32_t slot; /* where the return address is */
    int placed;
    place at; /* the run loop, for the times no translated code is below it */
};

enum { LEVEL_FAULT = 1, LEVEL_RESUME = 2, LEVEL_RETURN = 3, LEVEL_STEP = 4 };
/* Translated code reads here instead of raising EXC_STEP. */
#define STEP_ADDRESS 0xfffffff0u
uint64_t interp_call(struct gthread *g, uint32_t function, const uint32_t *args, unsigned count, double *fp);
__attribute__((noreturn)) void interp_start(struct gthread *g, uint32_t eip, uint32_t esp);
__attribute__((noreturn)) void interp_jump(struct icpu *c, int why);
int interp_many_left(struct icpu *c, uint32_t esp);
void interp_first_run(struct icore *t);
__attribute__((noreturn)) void interp_leave_frame(struct icpu *c, void *frame);
void interp_run(struct icpu *c);
void interp_run_begin(struct icpu *c);
void interp_arrive(struct icpu *c, int why);

static inline uint8_t mr8(uint32_t a) { return g_load8(g2h(a)); }
static inline uint16_t mr16(uint32_t a) { return g_load16(g2h(a)); }
static inline uint32_t mr32(uint32_t a) { return g_load32(g2h(a)); }
static inline uint64_t mr64(uint32_t a) { return g_load64(g2h(a)); }
static inline void mr128(uint32_t a, xmm_t *v) { memcpy(v, g2h(a), 16); }
static inline void mw8(uint32_t a, uint8_t v) { g_store8(g2h(a), v); }
static inline void mw16(uint32_t a, uint16_t v) { g_store16(g2h(a), v); }
static inline void mw32(uint32_t a, uint32_t v) { g_store32(g2h(a), v); }
static inline void mw64(uint32_t a, uint64_t v) { g_store64(g2h(a), v); }
static inline void mw128(uint32_t a, const xmm_t *v) { memcpy(g2h(a), v, 16); }

uint32_t interp_flags(struct icpu *c);
int interp_exec_probe(struct icpu *c, const struct insn *i);

static inline void interp_set_arith_flags(struct icpu *c, uint32_t flags)
{
    c->eflags = (c->eflags & ~F_ARITH) | (flags & F_ARITH);
    c->lf_op = LF_NONE;
}

void x87_reset(struct x87_state *f);
void x87_exec(struct icpu *c, const struct insn *i);
/* an instruction that leaves x87_ip and x87_data alone */
static inline int x87_controls(const struct insn *i)
{
    if (i->mod != 3) return (i->op == 0xd9 && i->reg >= 4) || (i->op == 0xdd && i->reg >= 4);
    return (i->op == 0xdb && i->reg == 4) || (i->op == 0xdf && i->reg == 4 && !i->rm);
}
static inline int x87_shows_pointers(const struct insn *i)
{
    return i->mod != 3 && ((i->op == 0xd9 && i->reg == 6) || (i->op == 0xdd && i->reg == 6) || (i->op == 0x1ae && !i->reg));
}
struct x87_pointers {
    uint32_t ip, data;
    uint16_t cs, ds, op;
};
struct x87_pointers x87_pointers(const struct icpu *c);
void x87_push(struct icpu *c, double value);
double x87_pop(struct icpu *c);
double x87_st0(const struct icpu *c);
double f80_to_double(const uint8_t bytes[10]);
void double_to_f80(double value, uint8_t bytes[10]);

int sse_exec(struct icpu *c, const struct insn *i);
void sse_fxsave_image(const struct icpu *c, uint8_t img[288]);
void sse_fxrstor_image(struct icpu *c, const uint8_t img[288]);
typedef void (*sse_vop)(xmm_t *d, const xmm_t *s, int n);
sse_vop sse_xmm_int_op(const struct insn *i);

#endif
