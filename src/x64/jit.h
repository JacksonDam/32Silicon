#ifndef S32_X64_JIT_H
#define S32_X64_JIT_H

#include "cpu.h"
#include "jit_emit.h"

/* The translator: hot blocks of the program as arm64 code.

   rdi rsi rdx rcx r8 r9 r10 r11 are in x0 to x7, rax in x8, rbx rbp rsp r12 to r15 in x19 to x25; xmm0 to 7 in v0 to v7,
   xmm8 to 15 in v16 to v23. x26: a byte with the parity that PF stands for; x27: the stack of return addresses;
   x28: struct x64_cpu. x9 to x17, x30 and v24 to v31 are free, x14 and x15 hold addresses of operands from one
   instruction to the next.

   Between blocks NZCV holds SF, ZF, the inverse of CF and OF, as an arm64 compare leaves them; AF is in memory. */

enum { R_PF = 26, R_SHADOW = 27, R_CPU = 28, R_LR = 30 };
enum { T0 = 9, T1, T2, T3, T4, EA0 = 14, EA1, T5, T6 };
enum { V0 = 24, V1, V2, V3, V4, V5, V6, V7 };

extern const uint8_t x64_host_reg[16];
#define G(n) ((unsigned)x64_host_reg[n])
#define VX(n) ((unsigned)(n) < 8 ? (unsigned)(n) : (unsigned)(n) + 8)

enum {
    JS_NZCV, JS_PF, JS_AF, JS_FPCR, JS_SHADOW,
    JS_TAKES,  /* the return address of a call whose result is taken over, see x64_takes_result */
    JS_DIRECT, /* in a function of the system that translated code has called: comes back to a stub and looks at wanted */
    JS_MODES,  /* MXCSR rounds or treats denormals in another way than usual */
    JS_CHANGES, JS_CHANGED_AT, /* changes of FPCR until the next look at how often they come */
};
#define AT_R(n) ((unsigned)(offsetof(struct x64_cpu, r) + 8 * (n)))
#define AT_X(n) ((unsigned)(offsetof(struct x64_cpu, x) + 16 * (n)))
#define AT_J(n) ((unsigned)(offsetof(struct x64_cpu, translated) + 8 * (n)))

/* flags in one byte */
enum { LV_C = 1, LV_P = 2, LV_A = 4, LV_Z = 8, LV_S = 16, LV_O = 32, LV_ALL = 63, LV_NZCV = LV_C | LV_Z | LV_S | LV_O };

/* what NZCV means at this point */
enum {
    FK_SUB,   /* the common form */
    FK_ADD,   /* C is CF */
    FK_LOGIC, /* CF and OF are 0, as C and V are */
    FK_FCMP,  /* as a comparison of two numbers with a fraction left it */
    FK_MUL,   /* NE: CF and OF are set */
};

/* conditions besides the arm64 ones */
enum { K_ALWAYS = 14, K_NEVER = 15, K_EQ_VS, K_NE_VC, K_REG };

enum { JIT_INSNS = 128, JIT_WORDS = 8192, JIT_EXITS = 200, JIT_LABELS = 1200, JIT_FIXES = 2400, JIT_LITS = 200 };

struct jspot { uint16_t at, guest; uint8_t kind; };

struct jblock {
    uint64_t start, end; /* in the program */
    struct jblock *next; /* with the same place in the table, newest first */
    struct jblock *next_near; /* that starts in the same page */
    uint32_t *entry, *checked; /* checked: behind the check of FPCR or the modes */
    uint32_t *hot, *cold;
    uint32_t hot_words, cold_words;
    uint32_t *stale;           /* leaves for the dispatcher with rip at the start */
    uint16_t spots, cold_spots;
    uint8_t light;
    struct jspot spot[];
};

struct jea { uint8_t valid, base, index, scale, seg; int64_t off; };

struct jcode { uint32_t *w; unsigned n; uint64_t base; };

struct jit {
    struct x64_cpu *c;
    struct jcode code[2]; /* hot, cold */
    int side;             /* the one that is being written */
    int bad;              /* no room: the block becomes shorter */
    unsigned labels, fixes, lits, exits, softs;
    uint32_t label[JIT_LABELS]; /* place + 1, with bit 31 for the cold side */
    struct { uint32_t at; uint16_t label; } fix[JIT_FIXES];
    struct { uint16_t label; uint8_t size; uint8_t v[16]; } lit[JIT_LITS];
    struct { uint64_t rip; uint16_t label; uint8_t fp; } exit[JIT_EXITS];
    uint32_t soft[2 * JIT_INSNS]; /* accesses that are only plain while x64_solo is set, with bit 31 for the cold side */
    struct jspot spot[JIT_INSNS + 1], cold_spot[2 * JIT_INSNS];
    unsigned spots, cold_spots;

    struct xinsn in[JIT_INSNS];
    uint8_t text[15 * JIT_INSNS]; /* what compare is about */
    int compare;
    uint8_t live[JIT_INSNS]; /* flags that somebody reads after it */
    uint8_t alone[JIT_INSNS]; /* its operand is a stack slot that no other thread knows */
    unsigned count, k;       /* k: the current one */
    uint64_t start, limit;
    uint16_t start_label, entry_label;
    int fk;
    int light;    /* the block calculates in the usual modes only, and whether FPCR is the program's or 0 is all the same */
    int fp;       /* that is so here, or in other blocks: FPCR is the program's */
    int ended;
    unsigned mmx; /* the MMX registers that are marked as such, and bit 8 when the x87 stack is in that state */
    struct jea ea[2];
    unsigned next_ea;
    uint32_t written;        /* registers that the current instruction changes */
    uint32_t only8, only4;   /* vector registers of which only so many bytes are not 0 */
};

extern int x64_afp;     /* FEAT_AFP: arm64 can follow Intel's rules for NaN, denormals and the rest of the register */
extern int x64_ordered; /* loads and stores in Intel's order */
extern int x64_solo;    /* but not yet: the program has one thread, and shares no memory */

/* emitting */
static inline void o(struct jit *j, uint32_t word)
{
    struct jcode *s = &j->code[j->side];
    if (s->n < JIT_WORDS) s->w[s->n++] = word;
    else j->bad = 1;
}
static inline uint64_t j_pc(const struct jit *j) { return j->code[j->side].base + 4ull * j->code[j->side].n; }

unsigned j_label(struct jit *j);
void j_place(struct jit *j, unsigned label);
void j_branch(struct jit *j, uint32_t insn, unsigned label); /* insn without its distance */
void j_const(struct jit *j, unsigned d, uint64_t v);
void j_vconst(struct jit *j, unsigned d, uint64_t low, uint64_t high);
void j_cold(struct jit *j); /* the slow part of this instruction follows */
void j_hot(struct jit *j);
void j_add(struct jit *j, unsigned d, unsigned n, int64_t by); /* NZCV stays; d is no zero register */
unsigned j_exit(struct jit *j, uint64_t rip); /* a label */
void j_need_fp(struct jit *j);

/* one instruction does what one of Intel's does, NaN and the rest of the register included */
static inline int j_afp(const struct jit *j) { return x64_afp && !j->light; }

/* registers of the program */
static inline unsigned rr(unsigned n) { return G(n); }
static inline unsigned rw(struct jit *j, unsigned n) { j->written |= 1u << n; return G(n); }

/* operands in memory: a register and a displacement for an ordered or a u form, room for size bytes behind it */
struct jmem { unsigned reg; int disp; };
struct jmem j_mem(struct jit *j, const struct xinsn *i, unsigned size);
void j_load(struct jit *j, unsigned sz, unsigned t, struct jmem m);
void j_store(struct jit *j, unsigned sz, unsigned t, struct jmem m);
void j_access(struct jit *j, uint32_t insn); /* an ordered load or store, or its plain form where nobody else looks */
unsigned j_address(struct jit *j, struct jmem m, unsigned temp); /* in a register */
void j_vload(struct jit *j, unsigned sz, unsigned t, const struct xinsn *i);
void j_vstore(struct jit *j, unsigned sz, unsigned t, const struct xinsn *i);

/* flags */
static inline unsigned j_live(const struct jit *j) { return j->live[j->k]; }
void j_common(struct jit *j, unsigned live); /* makes NZCV what it is between blocks */
int j_cond(struct jit *j, unsigned cc);      /* an arm64 condition or one of K_*; K_REG: bit 0 of T0 */
void j_set_pf(struct jit *j, unsigned result);

/* the interpreter carries it out */
void j_interpret(struct jit *j, const struct xinsn *i);
void j_interpret_cold(struct jit *j, const struct xinsn *i, unsigned from, unsigned back); /* labels */

int j_int(struct jit *j, const struct xinsn *i); /* 0: not here */
int j_sse(struct jit *j, const struct xinsn *i);
void j_narrow(struct jit *j, const struct xinsn *i, uint32_t only8, uint32_t only4); /* only8 and only4 after it */
int j_mmx(struct jit *j, const struct xinsn *i);
int j_x87(struct jit *j, const struct xinsn *i);

/* vectors, for both kinds of registers; half: 8 bytes */
struct jthree { uint32_t base; uint8_t size; }; /* a V3 that does the same, base 0: there is none */
struct jthree j_plain(unsigned op);
void j_vshift(struct jit *j, unsigned d, unsigned size, int right, unsigned count, int half); /* right: 0 left, 1 with zeros, 2 with the sign */
void j_vsign(struct jit *j, unsigned d, unsigned s, unsigned size, int half);
int x64_uses_fp(const struct xinsn *i);
void x64_flag_effects(const struct xinsn *i, unsigned *reads, unsigned *kills);

/* jit.c. The lock is the one of cpu.c, and who calls the first group holds it. */
struct jblock *x64_translate(struct x64_cpu *c, uint64_t rip, uint64_t limit, int compare); /* nothing from limit on is read; compare: nobody tells when the code changes */
int x64_jit_full(void);           /* no room for another block */
int x64_jit_other_half(int free); /* go on in the other half, which is empty now when free is 1; 0: it is still in use */
void x64_jit_drop(uint64_t start, uint64_t end, void (*gone)(struct jblock *b));
struct jblock *x64_jit_find(uint64_t rip);
void x64_jit_link(uint32_t *data, const struct jblock *b);
int x64_jit_change_kind(struct x64_cpu *c, uint64_t start); /* 1: the block has to be translated again */
void x64_jit_forget_targets(void);
void x64_jit_in_child(void);
void x64_jit_share(void); /* no other thread is in translated code */
void x64_jit_set_method(uint64_t code, uint64_t selector, const uint32_t *to, int how);
int x64_jit_split(uint64_t pc);   /* an ordered access across 16 bytes gets another form; 0: this one cannot */

void x64_jit_init(void);
void x64_jit_run(struct x64_cpu *c, const uint32_t *code);
int x64_jit_has(uint64_t pc);
int x64_jit_is_stub(uint64_t pc);
void x64_jit_level(struct x64_cpu *c, struct xlevel *l); /* cpu.c */
__attribute__((noreturn)) void x64_jit_resume(struct x64_cpu *c, struct xlevel *l);
int x64_jit_state(struct x64_cpu *c, void *context); /* 1: stopped in translated code; everything of the program is now in c */
void x64_jit_enter_level(struct x64_cpu *c);
const uint32_t *x64_jit_returns(struct x64_cpu *c); /* rip is where the last call returns to: takes it from the stack. 0: it is not, or not translated */
void x64_jit_ready(struct x64_cpu *c); /* flags and rounding as translated code finds them */
int x64_jit_target_host(uint64_t function); /* 0: still by the dispatcher */
void x64_jit_forget_returns(uint64_t *from, uint64_t *to);

void x64_plan_order(struct jit *j); /* jit_order.c */
int x64_constant(uint64_t address); /* load.c: nobody writes there */

/* jit_private.c, with the lock as well */
void x64_private_entry(uint64_t rip);
void x64_private_read(uint64_t rip);
int x64_private(uint64_t rip); /* the instruction's operand is such a slot */
void x64_private_drop(uint64_t start, uint64_t end);

/* cpu.c */
extern int x64_jit;
const uint32_t *x64_jit_goes_to(uint64_t rip, uint32_t *data); /* the translation of what is there, and links an exit to it */
const uint32_t *x64_jit_host(struct x64_cpu *c); /* calls the system at rip. 0: the dispatcher goes on */
#endif
