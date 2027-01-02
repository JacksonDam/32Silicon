/*
 * x87 unit test: runs each instruction through x87_exec and through the real
 * x87 (Rosetta, via a JIT stub: frstor; <insn>; fnsave) and compares.
 *
 *   make -C tests/unit x87        (see tests/unit/Makefile)
 *
 * x86_64 build: live comparison; --record FILE also saves the hardware results
 * (FILE "-" streams them to stdout and moves the report to stderr).
 * arm64 build: --replay FILE checks the native build against those results.
 *
 * Columns: fail = mismatch; 1ulp = within 1 ulp where the hardware's 80-bit
 * result was double-rounded; >1ulp = transcendental beyond 1 ulp (reported,
 * not failed); range = hardware value outside double range (model limit);
 * rosetta = differs only by a known Rosetta 2 deviation (RS_* below).
 */
#include <math.h>
#include <setjmp.h>
#include <signal.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#include "../../src/interp/interp.h"

#define GADDR 0x1000u
#define SCRATCH 0x2000u
#define MEMSZ 112

#define SW_IE 0x0001u
#define SW_DE 0x0002u
#define SW_ZE 0x0004u
#define SW_OE 0x0008u
#define SW_UE 0x0010u
#define SW_PE 0x0020u
#define SW_SF 0x0040u
#define SW_C1 X87_C1
#define SW_UNEMULATED (SW_DE | SW_OE | SW_UE | SW_PE)
#define SW_ALL 0xffffu

enum { TOL_EXACT, TOL_ARITH, TOL_TRANS };

uint8_t *gmem_base, *gmem_low;
static uint8_t guest[0x3000] __attribute__((aligned(16)));
static sigjmp_buf emu_jump;

void interp_raise(struct icpu *c, int exception, uint32_t info)
{
    (void)info;
    c->exc = exception;
    siglongjmp(emu_jump, 1);
}

uint32_t interp_flags(struct icpu *c) { return c->eflags; }
int gmem_is_mapped(uint32_t address, uint32_t size) { return address + size <= sizeof(guest); }

static uint64_t bits(double d)
{
    uint64_t u;
    memcpy(&u, &d, 8);
    return u;
}

static double dbl(uint64_t u)
{
    double d;
    memcpy(&d, &u, 8);
    return d;
}

static uint64_t rs = 0x9e3779b97f4a7c15u;
static uint64_t rnd(void)
{
    rs ^= rs >> 12;
    rs ^= rs << 25;
    rs ^= rs >> 27;
    return rs * 0x2545f4914f6cdd1du;
}
static unsigned rndn(unsigned n) { return (unsigned)(rnd() % n); }

struct state {
    double st[8];
    uint8_t top, empty;
    uint16_t cw, sw;
    uint32_t eax, eflags;
    uint8_t mem[MEMSZ];
};

struct result {
    uint16_t cw, sw, tw, fault;
    uint32_t eax, eflags;
    uint64_t st[8];
    uint8_t raw[8][10];
    uint8_t mem[MEMSZ];
};

/* ---- reference encodings (independent of x87.c) ---- */

static void ref_d2x(double d, uint8_t *b)
{
    uint64_t u = bits(d), m;
    unsigned se = (unsigned)(u >> 63) << 15;
    if (isnan(d)) {
        m = (1ull << 63) | (u & 0xfffffffffffffull) << 11;
        se |= 0x7fff;
    } else if (isinf(d)) {
        m = 1ull << 63;
        se |= 0x7fff;
    } else if (d == 0) {
        m = 0;
    } else {
        int e;
        double fr = frexp(fabs(d), &e);
        m = (uint64_t)ldexp(fr, 64);
        se |= (unsigned)(e - 1 + 16383);
    }
    for (int k = 0; k < 8; k++) b[k] = (uint8_t)(m >> (8 * k));
    b[8] = (uint8_t)se;
    b[9] = (uint8_t)(se >> 8);
}

static uint64_t raw_mant(const uint8_t *b)
{
    uint64_t m;
    memcpy(&m, b, 8);
    return m;
}
static unsigned raw_se(const uint8_t *b) { return b[8] | b[9] << 8; }

static int raw_is_nan(const uint8_t *b)
{
    return (raw_se(b) & 0x7fff) == 0x7fff && (raw_mant(b) >> 63) && (raw_mant(b) << 1);
}

/* ---- hardware side ---- */

#if defined(__x86_64__)
static uint64_t raw_nan_to_d(const uint8_t *b)
{
    uint64_t m = raw_mant(b), frac = m >> 11 & 0xfffffffffffffull;
    if (!frac) frac = 1ull << 51;
    return (uint64_t)(raw_se(b) >> 15) << 63 | 0x7ffull << 52 | frac;
}

static unsigned ref_tag(double d) { return d == 0 ? 1 : isnan(d) || isinf(d) ? 2 : 0; }

static void build_image(const struct state *s, uint8_t *img)
{
    memset(img, 0, 108);
    unsigned tw = 0;
    for (unsigned p = 0; p < 8; p++) tw |= (s->empty >> p & 1 ? 3u : ref_tag(s->st[p])) << (2 * p);
    uint16_t sw = (uint16_t)((s->sw & ~0x3800u) | (unsigned)s->top << 11);
    memcpy(img, &s->cw, 2);
    memcpy(img + 4, &sw, 2);
    memcpy(img + 8, &tw, 2);
    for (unsigned i = 0; i < 8; i++) ref_d2x(s->st[(s->top + i) & 7], img + 28 + 10 * i);
}

static uint8_t *jit;
static size_t jit_used;
struct stub {
    uint32_t key;
    void *fn;
};
static struct stub stubs[8192];
static sigjmp_buf hw_jump;
static volatile sig_atomic_t hw_armed;

static void on_signal(int sig)
{
    if (hw_armed) {
        hw_armed = 0;
        siglongjmp(hw_jump, sig);
    }
    signal(sig, SIG_DFL);
    raise(sig);
}

typedef void (*stub_fn)(void *img, void *out, void *mem, uint64_t *regs);

static stub_fn stub_for(const uint8_t *code, int len)
{
    static const uint8_t pre[] = {0x53, 0x48, 0x89, 0xd3, 0x49, 0x89, 0xc8, 0x49, 0x8b, 0x00,
                                  0x41, 0xff, 0x70, 0x08, 0x9d, 0xdd, 0x27};
    static const uint8_t post[] = {0xdd, 0x36, 0x9c, 0x41, 0x8f, 0x40, 0x10, 0x49, 0x89, 0x00, 0x5b, 0xc3};
    uint32_t key = (uint32_t)len << 24;
    for (int k = 0; k < len; k++) key |= (uint32_t)code[k] << (8 * k);
    unsigned h = (key * 2654435761u) >> 19;
    while (stubs[h].fn && stubs[h].key != key) h = (h + 1) & 8191;
    if (stubs[h].fn) return (stub_fn)stubs[h].fn;
    uint8_t *p = jit + jit_used;
    memcpy(p, pre, sizeof pre);
    memcpy(p + sizeof pre, code, (size_t)len);
    memcpy(p + sizeof pre + len, post, sizeof post);
    jit_used += (sizeof pre + sizeof post + (size_t)len + 15) & ~(size_t)15;
    stubs[h].key = key;
    stubs[h].fn = p;
    return (stub_fn)p;
}

static uint64_t hw_x2d(const uint8_t *raw, unsigned rc)
{
    uint16_t cw = (uint16_t)(0x037f | rc << 10), old;
    double d;
    __asm__ volatile("fnstcw %0" : "=m"(old));
    __asm__ volatile("fldcw %0" ::"m"(cw));
    __asm__ volatile("fldt %1\n\tfstpl %0" : "=m"(d) : "m"(*(const struct { uint8_t b[10]; } *)raw));
    __asm__ volatile("fnclex\n\tfldcw %0" ::"m"(old));
    return bits(d);
}

static void hw_d2x(double d, uint8_t *raw)
{
    __asm__ volatile("fldl %1\n\tfstpt %0" : "=m"(*(struct { uint8_t b[10]; } *)raw) : "m"(d));
    __asm__ volatile("fnclex");
}

static void hw_run(const uint8_t *code, int len, const struct state *s, struct result *r)
{
    uint8_t img[108], out[108];
    uint8_t mem[MEMSZ];
    uint64_t regs[3] = {s->eax, s->eflags | 0x202u, 0};
    build_image(s, img);
    memset(out, 0, sizeof out);
    memcpy(mem, s->mem, MEMSZ);
    stub_fn fn = stub_for(code, len);
    memset(r, 0, sizeof *r);
    if (sigsetjmp(hw_jump, 1) == 0) {
        hw_armed = 1;
        fn(img, out, mem, regs);
        hw_armed = 0;
    } else {
        __asm__ volatile("fninit");
        r->fault = 1;
        return;
    }
    memcpy(&r->cw, out, 2);
    memcpy(&r->sw, out + 4, 2);
    memcpy(&r->tw, out + 8, 2);
    for (unsigned i = 0; i < 8; i++) {
        memcpy(r->raw[i], out + 28 + 10 * i, 10);
        r->st[i] = raw_is_nan(r->raw[i]) ? raw_nan_to_d(r->raw[i]) : hw_x2d(r->raw[i], r->cw >> 10 & 3);
    }
    memcpy(r->mem, mem, MEMSZ);
    r->eax = (uint32_t)regs[0];
    r->eflags = (uint32_t)regs[2] & F_ARITH;
}
#endif

static FILE *record_file, *replay_file, *forms_file;
static unsigned sample_every = 1;
static unsigned long sample_index;

static int sampled(void)
{
    if (!record_file && !replay_file) return 1;
    return sample_every <= 1 || sample_index++ % sample_every == 0;
}

/* Records hold only the non-empty registers, and memory only when it changed. */
#if defined(__x86_64__)
static void record(const struct result *r, const struct state *s)
{
    uint8_t live = !s, memchg = s && memcmp(r->mem, s->mem, MEMSZ);
    unsigned top = r->sw >> 11 & 7;
    for (unsigned i = 0; s && i < 8; i++)
        if ((r->tw >> (2 * ((top + i) & 7)) & 3) != 3) live |= (uint8_t)(1u << i);
    fwrite(r, offsetof(struct result, st), 1, record_file);
    fputc(live, record_file);
    fputc(memchg, record_file);
    for (unsigned i = 0; i < 8; i++)
        if (live >> i & 1) {
            fwrite(&r->st[i], 8, 1, record_file);
            fwrite(r->raw[i], 10, 1, record_file);
        }
    if (memchg) fwrite(r->mem, MEMSZ, 1, record_file);
}
#endif

static void replay(struct result *r, const struct state *s)
{
    memset(r, 0, sizeof *r);
    int live, memchg;
    if (fread(r, offsetof(struct result, st), 1, replay_file) != 1 || (live = fgetc(replay_file)) < 0 ||
        (memchg = fgetc(replay_file)) < 0) {
        fprintf(stderr, "replay file ended early\n");
        exit(2);
    }
    for (unsigned i = 0; i < 8; i++)
        if (live >> i & 1) {
            if (fread(&r->st[i], 8, 1, replay_file) != 1 || fread(r->raw[i], 10, 1, replay_file) != 1) exit(2);
        }
    if (memchg) {
        if (fread(r->mem, MEMSZ, 1, replay_file) != 1) exit(2);
    } else if (s) {
        memcpy(r->mem, s->mem, MEMSZ);
    }
}

static void hw_result(const uint8_t *code, int len, const struct state *s, struct result *r)
{
#if defined(__x86_64__)
    if (!replay_file) {
        hw_run(code, len, s, r);
        if (record_file) record(r, s);
        return;
    }
#else
    (void)code;
    (void)len;
#endif
    replay(r, s);
}

/* ---- emulator side ---- */

static void decode(const uint8_t *b, int len, struct insn *i)
{
    int k = 0;
    memset(i, 0, sizeof *i);
    if (b[0] == 0x66) {
        i->pfx = PFX_66;
        k = 1;
    }
    i->op = b[k];
    i->has_modrm = 1;
    i->modrm = b[k + 1];
    i->mod = i->modrm >> 6;
    i->reg = i->modrm >> 3 & 7;
    i->rm = i->modrm & 7;
    i->base = i->index = 0xff;
    i->seg = S_NONE;
    i->len = (uint8_t)len;
    if (i->mod != 3) {
        if (i->mod != 0 || i->rm != 3) abort();
        i->base = R_EBX;
    }
}

static void emu_setup(struct icpu *c, const struct state *s)
{
    memset(c, 0, sizeof *c);
    memcpy(c->fpu.st, s->st, sizeof s->st);
    c->fpu.top = s->top;
    c->fpu.empty = s->empty;
    c->fpu.cw = s->cw;
    c->fpu.sw = (uint16_t)(s->sw & ~0x3800u);
    c->r[R_EAX] = s->eax;
    c->r[R_EBX] = GADDR;
    c->eflags = s->eflags | 2;
    memcpy(guest + GADDR, s->mem, MEMSZ);
}

static void emu_extract(struct icpu *c, struct result *r)
{
    struct icpu t = *c;
    struct insn save;
    static const uint8_t fnsave_ebx[] = {0xdd, 0x33};
    memset(r, 0, sizeof *r);
    memcpy(r->mem, guest + GADDR, MEMSZ);
    decode(fnsave_ebx, 2, &save);
    t.r[R_EBX] = SCRATCH;
    x87_exec(&t, &save);
    const uint8_t *img = guest + SCRATCH;
    memcpy(&r->cw, img, 2);
    memcpy(&r->sw, img + 4, 2);
    memcpy(&r->tw, img + 8, 2);
    for (unsigned i = 0; i < 8; i++) {
        memcpy(r->raw[i], img + 28 + 10 * i, 10);
        r->st[i] = bits(c->fpu.st[(c->fpu.top + i) & 7]);
    }
    r->eax = c->r[R_EAX];
    r->eflags = c->eflags & F_ARITH;
}

static void emu_run(const uint8_t *code, int len, const struct state *s, struct result *r)
{
    static struct icpu c;
    struct insn i;
    decode(code, len, &i);
    emu_setup(&c, s);
    if (sigsetjmp(emu_jump, 0) == 0) {
        x87_exec(&c, &i);
        emu_extract(&c, r);
    } else {
        memset(r, 0, sizeof *r);
        r->fault = 1;
    }
}

/* ---- comparison and stats ---- */

struct stat {
    const char *name;
    long cases, fails, ulp1, ulpbig, rangeulp, rosetta;
    int maxulp, rshown, nshown;
    int shown;
};
static struct stat stats[256];
static int nstats;
static int verbose_limit = 3;
static long total_cases, total_fails;

static struct stat *stat_for(const char *name)
{
    for (int k = 0; k < nstats; k++)
        if (!strcmp(stats[k].name, name)) return &stats[k];
    stats[nstats].name = name;
    return &stats[nstats++];
}

static int64_t ord(uint64_t u) { return u >> 63 ? -(int64_t)(u & ~(1ull << 63)) : (int64_t)u; }

static int ulps(uint64_t a, uint64_t b)
{
    if (isnan(dbl(a)) || isnan(dbl(b))) return 1 << 30;
    int64_t d = ord(a) - ord(b);
    if (d < 0) d = -d;
    if (d > (1 << 29)) return 1 << 29;
    return (int)d;
}

static void dump_state(const struct state *s)
{
    printf("      top=%u empty=%02x cw=%04x sw=%04x eflags=%03x eax=%08x\n", s->top, s->empty, s->cw, s->sw,
           s->eflags, s->eax);
    for (unsigned i = 0; i < 8; i++) {
        unsigned p = (s->top + i) & 7;
        if (!(s->empty >> p & 1)) printf("      ST%u = %016llx (%.17g)\n", i, (unsigned long long)bits(s->st[p]), s->st[p]);
    }
    printf("      mem:");
    for (int k = 0; k < 16; k++) printf(" %02x", s->mem[k]);
    printf("\n");
}

static void dump_result(const char *who, const struct result *r)
{
    printf("    %s: fault=%u cw=%04x sw=%04x tw=%04x eflags=%03x eax=%08x\n", who, r->fault, r->cw, r->sw, r->tw,
           r->eflags, r->eax);
    unsigned top = r->sw >> 11 & 7;
    for (unsigned i = 0; i < 8; i++) {
        if ((r->tw >> (2 * ((top + i) & 7)) & 3) != 3)
            printf("      ST%u = %016llx (%.17g) raw %04x:%016llx\n", i, (unsigned long long)r->st[i], dbl(r->st[i]),
                   raw_se(r->raw[i]), (unsigned long long)raw_mant(r->raw[i]));
    }
    printf("      mem:");
    for (int k = 0; k < 16; k++) printf(" %02x", r->mem[k]);
    printf("\n");
}

/*
 * Known Rosetta 2 deviations from documented x87 behaviour. A case that only
 * passes once one of these is relaxed is counted in the "rosetta" column.
 */
#define RS_ES 0x01        /* never sets ES/B for pending unmasked exceptions */
#define RS_SF_NAN 0x02    /* stack fault: empty operand read as indefinite and NaN-propagated */
#define RS_C1_KEPT 0x04   /* leaves C1 unchanged where Intel clears it */
#define RS_ZE_SF 0x08     /* raises ZE even when the stack fault aborts the op */
#define RS_FULL_SKIP 0x10 /* no stack-overflow check (fbld) */
#define RS_PREM1_D63 0x20 /* fprem1 with exponent difference 63 truncates */
#define RS_TAGS_RAW 0x40  /* fnsave/fnstenv store the tag word as loaded, not recomputed */
#define RS_TRIG_RANGE 0x80 /* |x| >= 2^63 reports C2 before checking for stack overflow */
#define RS_F2XM1_INF 0x100 /* f2xm1(+inf) is +0 and f2xm1(-inf) is -0.5, not +inf and -1 */
#define RS_ENV_MASK 0x200  /* fnstenv leaves the exception masks unchanged */
#define RS_ALWAYS (RS_ES | RS_SF_NAN)

struct opts {
    int tol;
    uint16_t swmask;
    const uint8_t *memmask;
    unsigned rosetta;
    double (*ref)(double st0, double st1);
};

/* double-double helpers for exact references */
static void dd_norm(double s, double e, double *rh, double *rl)
{
    *rh = s + e;
    *rl = e - (*rh - s);
}

static void dd_add(double ah, double al, double bh, double bl, double *rh, double *rl)
{
    double s = ah + bh, z = s - ah, e = (ah - (s - z)) + (bh - z);
    dd_norm(s, e + al + bl, rh, rl);
}

static void dd_mul(double ah, double al, double bh, double bl, double *rh, double *rl)
{
    double p = ah * bh, e = fma(ah, bh, -p);
    dd_norm(p, e + ah * bl + al * bh, rh, rl);
}

static void dd_div(double ah, double al, double b, double *rh, double *rl)
{
    double q = ah / b, r = fma(-q, b, ah) + al;
    dd_norm(q, r / b, rh, rl);
}

/* y * log2(1 + x) from the log1p series in double-double, for |x| < 1 - sqrt(2)/2 */
static double ref_fyl2xp1(double x, double y)
{
    double ph = x, pl = 0, sh = 0, sl = 0;
    for (int k = 1; k < 400; k++) {
        double th, tl;
        dd_div(ph, pl, k, &th, &tl);
        if (!(k & 1)) {
            th = -th;
            tl = -tl;
        }
        dd_add(sh, sl, th, tl, &sh, &sl);
        if (fabs(th) <= 0x1p-110 * fabs(sh)) break;
        dd_mul(ph, pl, x, 0, &ph, &pl);
    }
    dd_mul(sh, sl, 0x1.71547652b82fep+0, 0x1.777d0ffda0d24p-56, &sh, &sl);
    dd_mul(sh, sl, y, 0, &sh, &sl);
    return sh + sl;
}

static int compare(const struct result *e, const struct result *h, const struct state *s, const struct opts *o,
                   unsigned relax, struct stat *st, char *why, size_t whylen)
{
    why[0] = 0;
    if (e->fault != h->fault) {
        snprintf(why, whylen, "fault emu=%u hw=%u", e->fault, h->fault);
        return 0;
    }
    if (e->fault) return 1;
    if ((relax & RS_FULL_SKIP) && s->empty == 0) return 1;
    if ((relax & RS_TRIG_RANGE) && !(s->empty >> s->top & 1) && fabs(s->st[s->top]) >= 9223372036854775808.0) return 1;
    if ((relax & RS_F2XM1_INF) && !(s->empty >> s->top & 1) && isinf(s->st[s->top])) return 1;
    if (relax & RS_PREM1_D63) {
        double a = s->st[s->top], b = s->st[(s->top + 1) & 7];
        if (isfinite(a) && isfinite(b) && a != 0 && b != 0 && ilogb(a) - ilogb(b) == 63) return 1;
    }
    int cw_rosetta = (relax & RS_ENV_MASK) && h->cw == s->cw && e->cw == (s->cw | 0x3f);
    if (e->cw != h->cw && !cw_rosetta) {
        snprintf(why, whylen, "cw");
        return 0;
    }
    unsigned top = h->sw >> 11 & 7;
    for (unsigned p = 0; p < 8; p++) {
        unsigned te = e->tw >> (2 * p) & 3, th = h->tw >> (2 * p) & 3;
        if ((te == 3) != (th == 3)) {
            snprintf(why, whylen, "empty mismatch phys %u", p);
            return 0;
        }
    }
    int worst = 0, range = 0, rc = h->cw >> 10 & 3, sf = !!(h->sw & SW_SF);
    for (unsigned i = 0; i < 8; i++) {
        unsigned p = (top + i) & 7, th = h->tw >> (2 * p) & 3, te = e->tw >> (2 * p) & 3;
        if (th == 3) continue;
        uint64_t a = e->st[i], b = h->st[i];
        int hwnan = raw_is_nan(h->raw[i]);
        uint8_t back[10];
        ref_d2x(dbl(b), back);
        int exact = hwnan || !memcmp(back, h->raw[i], 10);
        double hv = fabs(dbl(b));
        int outside = !exact && (hv < 2.2250738585072014e-308 || isinf(hv));
        if (outside) range = 1;
        if (a == b) {
            if (te != th && exact && !(relax & RS_TAGS_RAW)) {
                snprintf(why, whylen, "tag phys %u emu %u hw %u", p, te, th);
                return 0;
            }
            continue;
        }
        if ((relax & RS_SF_NAN) && sf && isnan(dbl(a)) && isnan(dbl(b))) continue;
        int u = ulps(a, b);
        if (u != 0 && u < (1 << 30)) {
            if (outside && u <= 1) continue;
            double da = dbl(a), db = dbl(b);
            if (o->tol == TOL_TRANS && u <= 4096 && isfinite(da) && isfinite(db) && signbit(da) == signbit(db) &&
                (da == 0) == (db == 0)) {
                if (u > worst) worst = u;
                continue;
            }
            if (o->tol == TOL_ARITH && u == 1 && !exact && rc == 0) {
                if (worst < 1) worst = 1;
                continue;
            }
        }
        snprintf(why, whylen, "ST%u emu %016llx hw %016llx (%d ulp%s)", i, (unsigned long long)a,
                 (unsigned long long)b, u, exact ? ", hw value is a double" : "");
        return 0;
    }
    unsigned swmask = o->swmask;
    if (range) swmask &= ~SW_C1;
    if ((relax & RS_ES) && !(h->sw & 0x8080)) swmask &= ~0x8080u;
    if ((relax & RS_C1_KEPT) && !((h->sw ^ s->sw) & SW_C1)) swmask &= ~SW_C1;
    if ((relax & RS_ZE_SF) && sf) swmask &= ~SW_ZE;
    if ((e->sw ^ h->sw) & swmask) {
        snprintf(why, whylen, "sw diff %04x", (e->sw ^ h->sw) & swmask);
        return 0;
    }
    for (int k = 0; k < MEMSZ; k++) {
        if (o->memmask && !o->memmask[k]) continue;
        uint8_t diff = e->mem[k] ^ h->mem[k];
        if ((relax & RS_ES) && o->memmask && (k == 4 || k == 5) && !(h->mem[k] & 0x80)) diff &= 0x7f;
        if (diff) {
            snprintf(why, whylen, "mem[%d] emu %02x hw %02x", k, e->mem[k], h->mem[k]);
            return 0;
        }
    }
    if (e->eax != h->eax) {
        snprintf(why, whylen, "eax");
        return 0;
    }
    if (e->eflags != h->eflags) {
        snprintf(why, whylen, "eflags emu %03x hw %03x", e->eflags, h->eflags);
        return 0;
    }
    if (!st) return 1;
    if (range) st->rangeulp++;
    if (worst > st->maxulp) st->maxulp = worst;
    if (worst == 1) st->ulp1++;
    else if (worst > 1) {
        st->ulpbig++;
        snprintf(why, whylen, "%d ulp", worst);
        return 2;
    }
    return 1;
}

static void run_alias(const char *name, const uint8_t *code, int len, const uint8_t *hwcode, int hwlen,
                      const struct state *s, const struct opts *o)
{
    struct result e, h;
    char why[160], why2[160];
    struct stat *st = stat_for(name);
    if (!sampled()) return;
    if (forms_file) {
        for (int k = 0; k < len; k++) fprintf(forms_file, "%02x", code[k]);
        fputc('\n', forms_file);
    }
    emu_run(code, len, s, &e);
    hw_result(hwcode, hwlen, s, &h);
    st->cases++;
    total_cases++;
    struct stat t;
    memset(&t, 0, sizeof t);
    int ok = compare(&e, &h, s, o, 0, &t, why, sizeof why);
    if (ok != 0 && !(ok == 2 && o->ref)) {
        st->rangeulp += t.rangeulp;
        st->ulp1 += t.ulp1;
        st->ulpbig += t.ulpbig;
        if (t.maxulp > st->maxulp) st->maxulp = t.maxulp;
    }
    if (ok == 1) return;
    if (o->ref && !e.fault && !h.fault) {
        double ref = o->ref(s->st[s->top], s->st[(s->top + 1) & 7]);
        if (ulps(e.st[0], bits(ref)) <= 1 && (e.sw & SW_IE) == (h.sw & SW_IE)) {
            if (ulps(h.st[0], bits(ref)) <= 1) {
                st->ulp1++;
                return;
            }
            st->rosetta++;
            if (st->rshown++ < verbose_limit / 2)
                printf("ROSETTA %s: inaccurate (%s); emulator within 1 ulp of exact %016llx\n", name, why,
                       (unsigned long long)bits(ref));
            return;
        }
    }
    if (ok == 0 && compare(&e, &h, s, o, RS_ALWAYS | o->rosetta, NULL, why2, sizeof why2)) {
        st->rosetta++;
        if (st->rshown++ < verbose_limit / 2) printf("ROSETTA %s: %s\n", name, why);
        return;
    }
    if (ok == 0) {
        st->fails++;
        total_fails++;
    } else if (o->ref) {
        st->ulpbig += t.ulpbig;
        if (t.maxulp > st->maxulp) st->maxulp = t.maxulp;
    }
    if ((ok == 0 ? st->shown++ : st->nshown++) < verbose_limit) {
        printf("%s %s [", ok == 0 ? "FAIL" : "NOTE", name);
        for (int k = 0; k < len; k++) printf("%s%02x", k ? " " : "", code[k]);
        printf("]: %s\n", why);
        dump_state(s);
        dump_result("emu", &e);
        dump_result("hw ", &h);
    }
}

static void run_case(const char *name, const uint8_t *code, int len, const struct state *s, const struct opts *o)
{
    run_alias(name, code, len, code, len, s, o);
}

/* ---- value generators ---- */

static const uint64_t special_bits[] = {
    0x0000000000000000, 0x8000000000000000, 0x3ff0000000000000, 0xbff0000000000000, 0x3fe0000000000000,
    0xbfe0000000000000, 0x3ff8000000000000, 0xbff8000000000000, 0x4004000000000000, 0xc004000000000000,
    0x400c000000000000, 0x3fdfffffffffffff, 0x4000000000000000, 0x4008000000000000, 0x4024000000000000,
    0x3fb999999999999a, 0x3fd5555555555555, 0x400921fb54442d18, 0x3ff921fb54442d18, 0x7fefffffffffffff,
    0xffefffffffffffff, 0x0010000000000000, 0x8010000000000000, 0x0000000000000001, 0x800fffffffffffff,
    0x000fffffffffffff, 0x0000000012345678, 0x7ff0000000000000, 0xfff0000000000000, 0x7ff8000000000000,
    0xfff8000000000000, 0x7ff8000000001234, 0xfffc0000deadbeef, 0x7ff0000000000001, 0x7ff4000000000000,
    0xfff0000000abcdef, 0x40dfffe000000000, 0x40e0000000000000, 0xc0e0001000000000, 0xc0e0000000000000,
    0x41dfffffffe00000, 0x41e0000000000000, 0xc1e0000000100000, 0xc1e0000000000000, 0x43e0000000000000,
    0xc3e0000000000000, 0x43dfffffffffffff, 0x43abc16d674ec800, 0x43abc16d674ec7ff, 0x4330000000000001,
    0x4340000000000000, 0x43e158e460913d00, 0x7e37e43c8800759c, 0x0000800000000000, 0x3cb0000000000000,
    0xc000000000000000, 0x4059000000000000, 0x3fe62e42fefa39ef, 0x3fd34413509f79ff, 0xbfd3333333333333,
    0x3fe8000000000000, 0x4012000000000000, 0x4016000000000000, 0x7fe0000000000000, 0x0018000000000000,
};
#define NSPECIAL (sizeof special_bits / sizeof special_bits[0])

static double special(void) { return dbl(special_bits[rndn(NSPECIAL)]); }

static double rand_finite(int spread)
{
    uint64_t sign = rnd() & (1ull << 63), e;
    if (spread) e = 1 + rndn(2046);
    else e = 1023 - 30 + rndn(60);
    return dbl(sign | e << 52 | (rnd() & 0xfffffffffffffull));
}

static double rand_double(void)
{
    unsigned k = rndn(16);
    if (k < 4) return special();
    if (k < 12) return rand_finite(0);
    if (k < 14) return rand_finite(1);
    uint64_t q = rnd();
    double v = (double)(int64_t)(q >> rndn(64));
    if (rnd() & 1) v += 0.5;
    return rnd() & 1 ? -v : v;
}

static double rand_plain(void) { return rand_finite(0); }

static double related(double a)
{
    switch (rndn(8)) {
    case 0: return a;
    case 1: return -a;
    case 2: return dbl(bits(a) + 1 + rndn(4));
    case 3: return dbl(bits(a) - 1 - rndn(4));
    case 4: return a * (1 + ldexp((double)rndn(1000), -40));
    case 5: return ldexp(a, (int)rndn(130) - 65);
    default: return rand_double();
    }
}

static const uint32_t special_f32[] = {
    0x00000000, 0x80000000, 0x3f800000, 0xbf800000, 0x3f000000, 0x00000001, 0x807fffff, 0x7f7fffff,
    0xff7fffff, 0x00800000, 0x7f800000, 0xff800000, 0x7fc00000, 0xffc00000, 0x7fc01234, 0x7f800001,
    0x7fa00000, 0xff812345, 0x46fffe00, 0x47000000, 0x4effffff, 0x4f000000, 0x5f000000, 0x3eaaaaab,
};

static uint32_t rand_f32(void)
{
    if (rndn(4) == 0) return special_f32[rndn(sizeof special_f32 / 4)];
    uint32_t sign = (uint32_t)rnd() & 0x80000000u;
    uint32_t e = rndn(3) ? 127 - 30 + rndn(60) : rndn(255);
    return sign | e << 23 | ((uint32_t)rnd() & 0x7fffff);
}

static const struct {
    uint16_t se;
    uint64_t m;
} special_f80[] = {
    {0x0000, 0},
    {0x8000, 0},
    {0x3fff, 0x8000000000000000},
    {0x4000, 0xc90fdaa22168c235},
    {0x3fff, 0x8000000000000400},
    {0x3fff, 0x8000000000000c00},
    {0x3fff, 0x8000000000000401},
    {0x3fff, 0x80000000000003ff},
    {0xbfff, 0xfffffffffffffc00},
    {0x43fe, 0xfffffffffffff800},
    {0x43fe, 0xfffffffffffffbff},
    {0x43fe, 0xfffffffffffffc00},
    {0xc3fe, 0xfffffffffffffc00},
    {0x43ff, 0x8000000000000000},
    {0x7ffe, 0xffffffffffffffff},
    {0x3c01, 0x8000000000000000},
    {0x3c00, 0xfffffffffffffc00},
    {0x3c00, 0xfffffffffffff800},
    {0x3bcd, 0x8000000000000000},
    {0x3bcc, 0x8000000000000000},
    {0x3bcc, 0x8000000000000001},
    {0xbbcc, 0xc000000000000000},
    {0x3bcb, 0xffffffffffffffff},
    {0x3bf0, 0xc000000000000000},
    {0x0001, 0x8000000000000000},
    {0x0000, 0x0000000000000001},
    {0x8000, 0x8000000000000000},
    {0x3fff, 0x4000000000000000},
    {0x7fff, 0x8000000000000000},
    {0xffff, 0x8000000000000000},
    {0x7fff, 0x0000000000000000},
    {0x7fff, 0xc000000000000000},
    {0xffff, 0xc000000000000000},
    {0x7fff, 0xc000000000012345},
    {0x7fff, 0x8000000000000001},
    {0xffff, 0xa000000000000000},
    {0x7fff, 0x4000000000000001},
    {0x403e, 0xffffffffffffffff},
    {0x403e, 0x8000000000000001},
    {0x4034, 0xfffffffffffffc00},
};

static void put_raw(uint8_t *b, unsigned se, uint64_t m)
{
    memcpy(b, &m, 8);
    b[8] = (uint8_t)se;
    b[9] = (uint8_t)(se >> 8);
}

static void rand_f80(uint8_t *b)
{
    unsigned k = rndn(8);
    if (k == 0) {
        unsigned j = rndn(sizeof special_f80 / sizeof special_f80[0]);
        put_raw(b, special_f80[j].se, special_f80[j].m);
        return;
    }
    unsigned sign = (unsigned)(rnd() & 1) << 15, e;
    if (k < 4) e = 16383 - 40 + rndn(80);
    else if (k < 6) e = 16383 - 1100 + rndn(2200);
    else e = 1 + rndn(0x7ffe);
    uint64_t m = rnd() | 1ull << 63;
    if (rndn(3) == 0) m = (m & ~0x7ffull) | (rndn(2) ? 0x400 : rndn(2) ? 0x3ff : 0x401);
    put_raw(b, sign | e, m);
}

/* ---- state helpers ---- */

static void init_state(struct state *s, int n)
{
    memset(s, 0, sizeof *s);
    s->top = (uint8_t)rndn(8);
    s->empty = 0xff;
    for (unsigned p = 0; p < 8; p++) s->st[p] = rand_plain();
    for (int i = 0; i < n; i++) {
        unsigned p = (s->top + (unsigned)i) & 7;
        s->empty &= (uint8_t)~(1u << p);
        s->st[p] = rand_double();
    }
    s->cw = 0x037f;
    s->sw = (uint16_t)(rnd() & 0x4700);
    if (rndn(4) == 0) s->sw |= (uint16_t)(rnd() & 0x7f);
    for (int k = 0; k < MEMSZ; k++) s->mem[k] = (uint8_t)rnd();
    s->eax = (uint32_t)rnd();
    s->eflags = (uint32_t)rnd() & F_ARITH;
}

static void set_st(struct state *s, unsigned i, double v)
{
    unsigned p = (s->top + i) & 7;
    s->st[p] = v;
    s->empty &= (uint8_t)~(1u << p);
}

static void clear_st(struct state *s, unsigned i) { s->empty |= (uint8_t)(1u << ((s->top + i) & 7)); }

static int nvalid(void)
{
    unsigned k = rndn(12);
    return k == 0 ? 0 : k == 1 ? 8 : 1 + (int)rndn(7);
}

static const uint16_t cw_configs[] = {
    0x037f, 0x037f, 0x037f, 0x027f, 0x007f, 0x077f, 0x0b7f, 0x0f7f, 0x067f, 0x0a7f, 0x0e7f, 0x047f, 0x087f, 0x0c7f,
};
static uint16_t rand_cw(void) { return cw_configs[rndn(sizeof cw_configs / 2)]; }
static uint16_t rc_cw(void) { return (uint16_t)(0x037f | rndn(4) << 10); }

static const struct opts O_EXACT = {TOL_EXACT, SW_ALL & ~SW_UNEMULATED, NULL, 0, NULL};
static const struct opts O_ARITH = {TOL_ARITH, SW_ALL & ~SW_UNEMULATED & ~SW_C1, NULL, 0, NULL};
static const struct opts O_TRANS = {TOL_TRANS, SW_ALL & ~SW_UNEMULATED & ~SW_C1, NULL, 0, NULL};
static const struct opts O_TRIG = {TOL_TRANS, SW_ALL & ~SW_UNEMULATED & ~SW_C1, NULL, RS_TRIG_RANGE, NULL};
static const struct opts O_YL2XP1 = {TOL_TRANS, SW_ALL & ~SW_UNEMULATED & ~SW_C1, NULL, 0, ref_fyl2xp1};
static const struct opts O_F2XM1 = {TOL_TRANS, SW_ALL & ~SW_UNEMULATED & ~SW_C1, NULL, RS_F2XM1_INF, NULL};
static const struct opts O_FILD = {TOL_EXACT, SW_ALL & ~SW_UNEMULATED, NULL, RS_C1_KEPT, NULL};
static const struct opts O_FBLD = {TOL_EXACT, SW_ALL & ~SW_UNEMULATED, NULL, RS_C1_KEPT | RS_FULL_SKIP, NULL};
static const struct opts O_LDST = {TOL_EXACT, SW_ALL & ~SW_UNEMULATED, NULL, RS_C1_KEPT, NULL};
static const struct opts O_XTRACT = {TOL_EXACT, SW_ALL & ~SW_UNEMULATED, NULL, RS_ZE_SF, NULL};
static const struct opts O_PREM1 = {TOL_EXACT, SW_ALL & ~SW_UNEMULATED, NULL, RS_PREM1_D63, NULL};
static const struct opts O_ENVLD = {TOL_EXACT, SW_ALL & ~SW_UNEMULATED, NULL, RS_TAGS_RAW, NULL};

static void run2(const char *name, uint8_t op, uint8_t modrm, const struct state *s, const struct opts *o)
{
    uint8_t code[2] = {op, modrm};
    run_case(name, code, 2, s, o);
}

static uint8_t memrm(unsigned reg) { return (uint8_t)(reg << 3 | 3); }

/* ---- tests ---- */

static void test_conversions(void)
{
#if defined(__x86_64__)
    for (uint64_t k = 0; k < 4000; k++) {
        double d = k < NSPECIAL ? dbl(special_bits[k]) : dbl(k * 0x9e3779b97f4a7c15u);
        if (isnan(d) && !(bits(d) & (1ull << 51))) continue;
        uint8_t a[10], b[10];
        ref_d2x(d, a);
        hw_d2x(d, b);
        if (memcmp(a, b, 10)) {
            fprintf(stderr, "test harness ref_d2x disagrees with hardware for %016llx\n", (unsigned long long)bits(d));
            exit(2);
        }
    }
#endif
    struct stat *st = stat_for("double_to_f80()");
    for (int k = 0; k < 20000; k++) {
        double d = k < (int)NSPECIAL ? dbl(special_bits[k]) : k & 1 ? rand_double() : rand_finite(1);
        if (k % 7 == 0) d = dbl(rnd() & 0x800fffffffffffffull);
        uint8_t e[10], r[10];
        double_to_f80(d, e);
        ref_d2x(d, r);
        if (!sampled()) continue;
        struct result h;
        memset(&h, 0, sizeof h);
#if defined(__x86_64__)
        if (!replay_file) {
            hw_d2x(d, h.raw[0]);
            if (record_file) record(&h, NULL);
        } else
#endif
            hw_result(NULL, 0, NULL, &h);
        int snan = isnan(d) && !(bits(d) & (1ull << 51));
        if (snan) h.raw[0][7] &= 0xbf;
        st->cases++;
        total_cases++;
        if (memcmp(e, h.raw[0], 10) || memcmp(e, r, 10)) {
            st->fails++;
            total_fails++;
            if (st->shown++ < verbose_limit)
                printf("FAIL double_to_f80(%016llx): emu %04x:%016llx hw %04x:%016llx\n", (unsigned long long)bits(d),
                       raw_se(e), (unsigned long long)raw_mant(e), raw_se(h.raw[0]),
                       (unsigned long long)raw_mant(h.raw[0]));
        }
    }
    st = stat_for("f80_to_double()");
    for (int k = 0; k < 30000; k++) {
        uint8_t b[10];
        if (k < (int)(sizeof special_f80 / sizeof special_f80[0])) put_raw(b, special_f80[k].se, special_f80[k].m);
        else rand_f80(b);
        uint64_t e = bits(f80_to_double(b));
        if (!sampled()) continue;
        struct result h;
        memset(&h, 0, sizeof h);
#if defined(__x86_64__)
        if (!replay_file) {
            h.st[0] = hw_x2d(b, 0);
            if (record_file) record(&h, NULL);
        } else
#endif
            hw_result(NULL, 0, NULL, &h);
        uint64_t ec = isnan(dbl(e)) ? e | 1ull << 51 : e;
        int sig_ok = !raw_is_nan(b) || ((raw_mant(b) >> 62 & 1) == (e >> 51 & 1)) || !(raw_mant(b) >> 11 & 0xfffffffffffffull);
        st->cases++;
        total_cases++;
        if (ec != h.st[0] || !sig_ok) {
            st->fails++;
            total_fails++;
            if (st->shown++ < verbose_limit)
                printf("FAIL f80_to_double(%04x:%016llx): emu %016llx hw %016llx\n", raw_se(b),
                       (unsigned long long)raw_mant(b), (unsigned long long)e, (unsigned long long)h.st[0]);
        }
    }
}

static void test_loads(void)
{
    struct state s;
    for (int k = 0; k < 4000; k++) {
        init_state(&s, nvalid());
        s.cw = rc_cw();
        uint32_t f = rand_f32();
        memcpy(s.mem, &f, 4);
        run2("fld m32", 0xd9, memrm(0), &s, &O_EXACT);

        init_state(&s, nvalid());
        double d = rand_double();
        memcpy(s.mem, &d, 8);
        run2("fld m64", 0xdd, memrm(0), &s, &O_EXACT);

        init_state(&s, nvalid());
        s.cw = rc_cw();
        rand_f80(s.mem);
        run2("fld m80", 0xdb, memrm(5), &s, &O_EXACT);

        init_state(&s, nvalid());
        run2("fild m16", 0xdf, memrm(0), &s, &O_FILD);
        init_state(&s, nvalid());
        if (rndn(4) == 0) memcpy(s.mem, (uint32_t[]){0x80000000u}, 4);
        run2("fild m32", 0xdb, memrm(0), &s, &O_FILD);

        init_state(&s, nvalid());
        s.cw = rc_cw();
        uint64_t q = rnd();
        q >>= rndn(64);
        if (rnd() & 1) q = -q;
        if (rndn(8) == 0) q = 1ull << 63;
        memcpy(s.mem, &q, 8);
        run2("fild m64", 0xdf, memrm(5), &s, &O_FILD);

        init_state(&s, nvalid());
        s.cw = rc_cw();
        for (int j = 0; j < 9; j++) {
            unsigned hi = rndn(10);
            s.mem[j] = (uint8_t)(hi << 4 | rndn(10));
        }
        if (rndn(8) == 0) {
            unsigned at = rndn(9);
            s.mem[at] = (uint8_t)rnd();
        }
        if (rndn(6) == 0) memset(s.mem, 0, 9);
        s.mem[9] = rnd() & 1 ? 0x80 : 0;
        run2("fbld", 0xdf, memrm(4), &s, &O_FBLD);
    }
}

static double int_edge(void)
{
    static const double lims[] = {32767, 32768, -32768, -32769, 2147483647, 2147483648.0, -2147483648.0, -2147483649.0,
                                  9223372036854775807.0, -9223372036854775808.0, 1e18, -1e18, 999999999999999872.0};
    unsigned j = rndn(13), k = rndn(5);
    switch (rndn(6)) {
    case 0: return lims[j] + (k - 2.0) * 0.25;
    case 1: return (double)((int64_t)rndn(2000) - 1000) + 0.5;
    case 2: return (double)((int64_t)rndn(2000) - 1000) + (rndn(2) ? 0.25 : 0.75);
    case 3: return dbl(bits(lims[j]) + k % 3 - 1);
    default: return rand_double();
    }
}

static void test_stores(void)
{
    struct state s;
    static const struct {
        const char *name;
        uint8_t op, reg;
    } st_ops[] = {
        {"fst m32", 0xd9, 2},    {"fstp m32", 0xd9, 3},   {"fst m64", 0xdd, 2},    {"fstp m64", 0xdd, 3},
        {"fstp m80", 0xdb, 7},   {"fist m16", 0xdf, 2},   {"fistp m16", 0xdf, 3},  {"fist m32", 0xdb, 2},
        {"fistp m32", 0xdb, 3},  {"fistp m64", 0xdf, 7},  {"fisttp m16", 0xdf, 1}, {"fisttp m32", 0xdb, 1},
        {"fisttp m64", 0xdd, 1}, {"fbstp", 0xdf, 6},
    };
    for (int k = 0; k < 2500; k++) {
        for (unsigned j = 0; j < sizeof st_ops / sizeof st_ops[0]; j++) {
            init_state(&s, rndn(10) == 0 ? 0 : 1 + (int)rndn(8));
            s.cw = rc_cw();
            if (!(s.empty >> s.top & 1)) set_st(&s, 0, j >= 5 ? int_edge() : rndn(3) ? rand_double() : rand_finite(1));
            if (j == 0 || j == 1) {
                if (rndn(3) == 0) {
                    float f;
                    uint32_t u = rand_f32();
                    memcpy(&f, &u, 4);
                    double v = (double)f;
                    if (!isnan(v)) set_st(&s, 0, dbl(bits(v) + rndn(5) - 2));
                }
            }
            run2(st_ops[j].name, st_ops[j].op, memrm(st_ops[j].reg), &s, &O_EXACT);
        }
    }
}

static void test_constants(void)
{
    static const char *names[] = {"fld1", "fldl2t", "fldl2e", "fldpi", "fldlg2", "fldln2", "fldz"};
    struct state s;
    for (int k = 0; k < 400; k++)
        for (unsigned j = 0; j < 7; j++) {
            init_state(&s, nvalid());
            s.cw = rc_cw();
            run2(names[j], 0xd9, (uint8_t)(0xe8 + j), &s, &O_EXACT);
        }
}

static void test_arith(void)
{
    static const char *ar[] = {"fadd", "fmul", "fcom", "fcomp", "fsub", "fsubr", "fdiv", "fdivr"};
    static const char *ir[] = {"fiadd", "fimul", "ficom", "ficomp", "fisub", "fisubr", "fidiv", "fidivr"};
    static char names[4][8][32];
    static char rnames[3][8][40];
    struct state s;
    for (unsigned r = 0; r < 8; r++) {
        snprintf(names[0][r], 32, "%s m32", ar[r]);
        snprintf(names[1][r], 32, "%s m64", ar[r]);
        snprintf(names[2][r], 32, "%s m32int", ir[r]);
        snprintf(names[3][r], 32, "%s m16int", ir[r]);
        snprintf(rnames[0][r], 40, "%s st,st(i) D8", ar[r]);
        snprintf(rnames[1][r], 40, "%s st(i),st DC", ar[r]);
        snprintf(rnames[2][r], 40, "%sp st(i),st DE", ar[r]);
    }
    for (int k = 0; k < 1500; k++) {
        for (unsigned r = 0; r < 8; r++) {
            const struct opts *o = (r == 2 || r == 3) ? &O_EXACT : &O_ARITH;
            for (unsigned form = 0; form < 4; form++) {
                init_state(&s, rndn(14) == 0 ? 0 : 1 + (int)rndn(8));
                s.cw = rand_cw();
                double a = rand_double();
                if (!(s.empty >> s.top & 1)) set_st(&s, 0, a);
                if (form == 0) {
                    uint32_t f;
                    if (rndn(3) == 0) {
                        float ff = (float)related(a);
                        memcpy(&f, &ff, 4);
                    } else {
                        f = rand_f32();
                    }
                    memcpy(s.mem, &f, 4);
                    run2(names[0][r], 0xd8, memrm(r), &s, o);
                } else if (form == 1) {
                    double b = related(a);
                    memcpy(s.mem, &b, 8);
                    run2(names[1][r], 0xdc, memrm(r), &s, o);
                } else if (form == 2) {
                    int32_t v = (int32_t)rnd();
                    v >>= rndn(32);
                    if (rndn(4) == 0 && fabs(a) < 2e9 && !isnan(a)) v = (int32_t)a;
                    memcpy(s.mem, &v, 4);
                    run2(names[2][r], 0xda, memrm(r), &s, o);
                } else {
                    int16_t v = (int16_t)rnd();
                    v = (int16_t)(v >> rndn(16));
                    if (rndn(4) == 0 && fabs(a) < 30000 && !isnan(a)) v = (int16_t)a;
                    memcpy(s.mem, &v, 2);
                    run2(names[3][r], 0xde, memrm(r), &s, o);
                }
            }
            for (unsigned form = 0; form < 3; form++) {
                if (form && (r == 2 || r == 3)) continue;
                init_state(&s, rndn(14) == 0 ? 0 : 1 + (int)rndn(8));
                s.cw = rand_cw();
                unsigned i = rndn(8);
                double a = rand_double();
                if (!(s.empty >> s.top & 1)) set_st(&s, 0, a);
                if (i && !(s.empty >> ((s.top + i) & 7) & 1)) set_st(&s, i, related(a));
                static const uint8_t ops[] = {0xd8, 0xdc, 0xde};
                run2(rnames[form][r], ops[form], (uint8_t)(0xc0 | r << 3 | i), &s, o);
            }
        }
    }
}

static void test_compares(void)
{
    static const struct {
        const char *name;
        uint8_t op, base;
        int regi;
        uint8_t hwop, hwbase;
    } cmp[] = {
        {"fucom st(i)", 0xdd, 0xe0, 1, 0, 0}, {"fucomp st(i)", 0xdd, 0xe8, 1, 0, 0}, {"fucompp", 0xda, 0xe9, 0, 0, 0},
        {"fcompp", 0xde, 0xd9, 0, 0, 0},      {"fucomi", 0xdb, 0xe8, 1, 0, 0},       {"fcomi", 0xdb, 0xf0, 1, 0, 0},
        {"fucomip", 0xdf, 0xe8, 1, 0, 0},     {"fcomip", 0xdf, 0xf0, 1, 0, 0},       {"ftst", 0xd9, 0xe4, 0, 0, 0},
        {"fxam", 0xd9, 0xe5, 0, 0, 0},        {"fcom st(i)", 0xd8, 0xd0, 1, 0, 0},   {"fcomp st(i)", 0xd8, 0xd8, 1, 0, 0},
        {"fcom2 (DC D0)", 0xdc, 0xd0, 1, 0xd8, 0xd0}, {"fcomp3 (DC D8)", 0xdc, 0xd8, 1, 0xd8, 0xd8},
        {"fcomp5 (DE D0)", 0xde, 0xd0, 1, 0xd8, 0xd8},
    };
    struct state s;
    for (int k = 0; k < 2500; k++) {
        for (unsigned j = 0; j < sizeof cmp / sizeof cmp[0]; j++) {
            init_state(&s, rndn(12) == 0 ? 0 : 1 + (int)rndn(8));
            unsigned i = cmp[j].regi ? rndn(8) : 1;
            double a = rand_double();
            if (!(s.empty >> s.top & 1)) set_st(&s, 0, a);
            if (!(s.empty >> ((s.top + i) & 7) & 1) && i) set_st(&s, i, related(a));
            if (j == 9 && rndn(3) == 0) clear_st(&s, 0);
            uint8_t code[2] = {cmp[j].op, (uint8_t)(cmp[j].base + (cmp[j].regi ? i : 0))};
            uint8_t hw[2] = {cmp[j].hwop ? cmp[j].hwop : code[0], (uint8_t)(cmp[j].hwop ? cmp[j].hwbase + i : code[1])};
            run_alias(cmp[j].name, code, 2, hw, 2, &s, &O_EXACT);
        }
    }
}

static void test_stack(void)
{
    static const struct {
        const char *name;
        uint8_t op, base;
        int regi;
        uint8_t hwop, hwbase;
    } ops[] = {
        {"fld st(i)", 0xd9, 0xc0, 1, 0, 0},
        {"fxch", 0xd9, 0xc8, 1, 0, 0},
        {"fst st(i)", 0xdd, 0xd0, 1, 0, 0},
        {"fstp st(i)", 0xdd, 0xd8, 1, 0, 0},
        {"ffree", 0xdd, 0xc0, 1, 0, 0},
        {"ffreep (DF C0)", 0xdf, 0xc0, 1, 0xdd, 0xc0},
        {"fincstp", 0xd9, 0xf7, 0, 0, 0},
        {"fdecstp", 0xd9, 0xf6, 0, 0, 0},
        {"fnop", 0xd9, 0xd0, 0, 0, 0},
        {"fstp1 (D9 D8)", 0xd9, 0xd8, 1, 0xdd, 0xd8},
        {"fstp8 (DF D0)", 0xdf, 0xd0, 1, 0xdd, 0xd8},
        {"fstp9 (DF D8)", 0xdf, 0xd8, 1, 0xdd, 0xd8},
        {"fxch4 (DD C8)", 0xdd, 0xc8, 1, 0xd9, 0xc8},
        {"fxch7 (DF C8)", 0xdf, 0xc8, 1, 0xd9, 0xc8},
        {"fchs", 0xd9, 0xe0, 0, 0, 0},
        {"fabs", 0xd9, 0xe1, 0, 0, 0},
    };
    static const uint16_t ccmask = (uint16_t)~(X87_C0 | X87_C1 | X87_C2 | X87_C3);
    struct state s;
    for (int k = 0; k < 1500; k++) {
        for (unsigned j = 0; j < sizeof ops / sizeof ops[0]; j++) {
            init_state(&s, nvalid());
            unsigned i = ops[j].regi ? rndn(8) : 0;
            struct opts o = j == 0 ? O_LDST : O_EXACT;
            if (j == 4 || j == 5 || j == 8) o.swmask &= ccmask;
            uint8_t code[2] = {ops[j].op, (uint8_t)(ops[j].base + i)};
            uint8_t hw[6] = {ops[j].hwop, (uint8_t)(ops[j].hwbase + i), 0xdd, 0xc0, 0xd9, 0xf7};
            if (!ops[j].hwop) run_case(ops[j].name, code, 2, &s, &o);
            else run_alias(ops[j].name, code, 2, hw, j == 5 ? 6 : 2, &s, &o);
        }
        static const char *cm[] = {"fcmovb", "fcmove", "fcmovbe", "fcmovu", "fcmovnb", "fcmovne", "fcmovnbe", "fcmovnu"};
        for (unsigned j = 0; j < 8; j++) {
            init_state(&s, nvalid());
            s.eflags = (uint32_t)rnd() & (F_CF | F_ZF | F_PF);
            unsigned i = rndn(8);
            run2(cm[j], j < 4 ? 0xda : 0xdb, (uint8_t)(0xc0 | (j & 3) << 3 | i), &s, &O_EXACT);
        }
    }
}

static void test_unary(void)
{
    struct state s;
    for (int k = 0; k < 4000; k++) {
        init_state(&s, nvalid());
        s.cw = rand_cw();
        if (!(s.empty >> s.top & 1) && rndn(4)) set_st(&s, 0, fabs(rand_double()));
        run2("fsqrt", 0xd9, 0xfa, &s, &O_ARITH);

        init_state(&s, nvalid());
        s.cw = rc_cw();
        if (!(s.empty >> s.top & 1)) set_st(&s, 0, int_edge());
        run2("frndint", 0xd9, 0xfc, &s, &O_EXACT);

        init_state(&s, nvalid());
        run2("fxtract", 0xd9, 0xf4, &s, &O_XTRACT);

        init_state(&s, rndn(10) == 0 ? 1 : 2 + (int)rndn(7));
        if (!(s.empty >> ((s.top + 1) & 7) & 1)) {
            switch (rndn(4)) {
            case 0: set_st(&s, 1, (double)((int)rndn(200) - 100)); break;
            case 1: set_st(&s, 1, ((int)rndn(4000) - 2000) / 3.0); break;
            case 2: set_st(&s, 1, (double)((int)rndn(4400) - 2200)); break;
            default: break;
            }
        }
        run2("fscale", 0xd9, 0xfd, &s, &O_EXACT);
    }
}

/* Intel leaves f2xm1 outside [-1, 1] and fyl2xp1 outside |x| < 1 - sqrt(2)/2 undefined. */
static int outside_domain(const struct state *s, double limit, int inf_undefined)
{
    if (s->empty >> s->top & 1) return 0;
    double x = s->st[s->top];
    if (isnan(x)) return 0;
    if (isinf(x)) return inf_undefined;
    return fabs(x) > limit;
}

static void test_transcendental(void)
{
    struct state s;
    for (int k = 0; k < 3000; k++) {
        static const struct {
            const char *name;
            uint8_t modrm;
        } tr[] = {{"fsin", 0xfe}, {"fcos", 0xff}, {"fsincos", 0xfb}, {"fptan", 0xf2}};
        for (unsigned j = 0; j < 4; j++) {
            init_state(&s, nvalid());
            if (!(s.empty >> s.top & 1)) {
                double v;
                switch (rndn(6)) {
                case 0: v = rand_double(); break;
                case 1: v = ldexp((double)(rnd() >> 11), -53) * 2e6 - 1e6; break;
                case 2: v = (double)((int)rndn(40) - 20) * 1.5707963267948966; break;
                default: v = ldexp((double)(rnd() >> 11), -53) * 20 - 10; break;
                }
                set_st(&s, 0, v);
            }
            run2(tr[j].name, 0xd9, tr[j].modrm, &s, &O_TRIG);
        }

        init_state(&s, rndn(10) == 0 ? 1 : 2 + (int)rndn(7));
        if (rndn(3) && !(s.empty >> ((s.top + 1) & 7) & 1)) {
            set_st(&s, 0, ldexp((double)(rnd() >> 11), -53) * 20 - 10);
            set_st(&s, 1, ldexp((double)(rnd() >> 11), -53) * 20 - 10);
        }
        run2("fpatan", 0xd9, 0xf3, &s, &O_TRANS);

        init_state(&s, nvalid());
        if (!(s.empty >> s.top & 1) && rndn(5)) set_st(&s, 0, ldexp((double)(rnd() >> 11), -52) - 1);
        if (!(s.empty >> s.top & 1) && rndn(6) == 0) {
            double m = ldexp(1.0, -(int)rndn(60));
            set_st(&s, 0, rnd() & 1 ? m : -m);
        }
        if (!outside_domain(&s, 1.0, 0)) run2("f2xm1", 0xd9, 0xf0, &s, &O_F2XM1);

        static const double ys[] = {1.0, 0x1.62e42fefa39efp-1, 0x1.34413509f79ffp-2, -1.0, 2.0, 0.5};
        init_state(&s, rndn(10) == 0 ? 1 : 2 + (int)rndn(7));
        if (rndn(5) && !(s.empty >> ((s.top + 1) & 7) & 1)) {
            set_st(&s, 0, fabs(rand_finite(rndn(3) == 0)));
            set_st(&s, 1, rndn(2) ? ys[rndn(6)] : rand_finite(0));
        }
        run2("fyl2x", 0xd9, 0xf1, &s, &O_TRANS);

        init_state(&s, rndn(10) == 0 ? 1 : 2 + (int)rndn(7));
        if (rndn(5) && !(s.empty >> ((s.top + 1) & 7) & 1)) {
            double m = ldexp((double)(rnd() >> 11), -53) * 2 - 1;
            set_st(&s, 0, m * 0.29 * ldexp(1.0, -(int)rndn(30)));
            set_st(&s, 1, rndn(2) ? ys[rndn(6)] : rand_finite(0));
        }
        if (!outside_domain(&s, 0.29289321881345247, 1)) run2("fyl2xp1", 0xd9, 0xf9, &s, &O_YL2XP1);
    }
}

static void test_fprem(void)
{
    struct state s;
    for (int k = 0; k < 6000; k++) {
        for (unsigned j = 0; j < 2; j++) {
            init_state(&s, rndn(10) == 0 ? 1 : 2 + (int)rndn(7));
            if (rndn(5) && !(s.empty >> ((s.top + 1) & 7) & 1)) {
                double b = rand_finite(0);
                double a = ldexp(rand_finite(0), (int)rndn(200) - 40);
                if (rndn(4) == 0) {
                    double q = (double)rndn(20), half = ldexp(b, -(int)rndn(3) - 1);
                    a = b * q + (rnd() & 1 ? half : -half);
                }
                set_st(&s, 0, a);
                set_st(&s, 1, b);
            }
            run2(j ? "fprem1" : "fprem", 0xd9, j ? 0xf5 : 0xf8, &s, j ? &O_PREM1 : &O_EXACT);
        }
    }
}

static void rand_env_image(uint8_t *m, int small)
{
    uint16_t cw = (uint16_t)rnd(), sw = (uint16_t)rnd(), tw = (uint16_t)rnd();
    if (rndn(2)) cw = (uint16_t)((cw & 0x0f00) | 0x7f);
    if (rndn(2)) sw &= 0x7f00 | 0x3f;
    if (rndn(3) == 0) tw = 0xffff;
    unsigned k = small ? 2 : 4;
    memcpy(m, &cw, 2);
    memcpy(m + k, &sw, 2);
    memcpy(m + 2 * k, &tw, 2);
}

static void test_control(void)
{
    static uint8_t envmask[MEMSZ];
    for (int k = 0; k < MEMSZ; k++) envmask[k] = 1;
    for (int k = 12; k < 28; k++) envmask[k] = 0;
    envmask[2] = envmask[3] = envmask[6] = envmask[7] = envmask[10] = envmask[11] = 0;
    struct opts oenv = {TOL_EXACT, SW_ALL & ~SW_UNEMULATED, envmask, RS_ENV_MASK, NULL};
    struct state s;
    for (int k = 0; k < 1500; k++) {
        init_state(&s, nvalid());
        s.sw = (uint16_t)(rnd() & 0x477f);
        run2("fninit", 0xdb, 0xe3, &s, &O_EXACT);
        init_state(&s, nvalid());
        s.sw = (uint16_t)(rnd() & 0x477f);
        run2("fnclex", 0xdb, 0xe2, &s, &O_EXACT);
        init_state(&s, nvalid());
        s.sw = (uint16_t)(rnd() & 0x477f);
        struct opts nocc = O_EXACT;
        run2("feni (DB E0)", 0xdb, 0xe0, &s, &nocc);
        run2("fdisi (DB E1)", 0xdb, 0xe1, &s, &nocc);
        run_alias("fsetpm (DB E4)", (const uint8_t[]){0xdb, 0xe4}, 2, (const uint8_t[]){0xd9, 0xd0}, 2, &s, &nocc);

        init_state(&s, nvalid());
        s.sw = (uint16_t)(rnd() & 0x473f);
        uint16_t cw = (uint16_t)rnd();
        if (rndn(2)) cw = (uint16_t)((cw & 0x0f00) | 0x7f);
        memcpy(s.mem, &cw, 2);
        run2("fldcw", 0xd9, memrm(5), &s, &O_EXACT);
        init_state(&s, nvalid());
        s.cw = rand_cw();
        if (rndn(4) == 0) s.cw &= (uint16_t)~(rnd() & 0x3f);
        run2("fnstcw", 0xd9, memrm(7), &s, &O_EXACT);
        init_state(&s, nvalid());
        s.sw = (uint16_t)(rnd() & 0x477f);
        run2("fnstsw m16", 0xdd, memrm(7), &s, &O_EXACT);
        init_state(&s, nvalid());
        s.sw = (uint16_t)(rnd() & 0x477f);
        run2("fnstsw ax", 0xdf, 0xe0, &s, &O_EXACT);

        init_state(&s, nvalid());
        s.sw = (uint16_t)(rnd() & 0x477f);
        s.cw = rand_cw();
        if (rndn(2)) s.cw &= (uint16_t)~(rnd() & 0x3f);
        run2("fnstenv", 0xd9, memrm(6), &s, &oenv);
        init_state(&s, nvalid());
        s.sw = (uint16_t)(rnd() & 0x477f);
        run2("fnsave", 0xdd, memrm(6), &s, &oenv);

        init_state(&s, nvalid());
        rand_env_image(s.mem, 0);
        run2("fldenv", 0xd9, memrm(4), &s, &O_ENVLD);

        init_state(&s, nvalid());
        rand_env_image(s.mem, 0);
        for (unsigned i = 0; i < 8; i++) {
            if (rndn(3)) ref_d2x(rand_double(), s.mem + 28 + 10 * i);
            else rand_f80(s.mem + 28 + 10 * i);
        }
        run2("frstor", 0xdd, memrm(4), &s, &O_ENVLD);
    }
}

static void check(int cond, const char *what);

static void emu_exec(struct icpu *c, const uint8_t *code, int len, uint32_t ebx)
{
    struct insn i;
    decode(code, len, &i);
    c->r[R_EBX] = ebx;
    x87_exec(c, &i);
}

/* Rosetta ignores the operand-size prefix on these, so the 14/94-byte layouts are checked against the 28/108-byte ones. */
static void test_control16(void)
{
    static struct icpu a, b;
    struct state s;
    for (int k = 0; k < 300; k++) {
        init_state(&s, nvalid());
        s.sw = (uint16_t)(rnd() & 0x477f);
        emu_setup(&a, &s);
        b = a;
        uint8_t *m16 = guest + 0x2200, *m32 = guest + 0x2400;
        memset(m16, 0xa5, 128);
        emu_exec(&a, (const uint8_t[]){0x66, 0xdd, 0x33}, 3, 0x2200);
        emu_exec(&b, (const uint8_t[]){0xdd, 0x33}, 2, 0x2400);
        int ok = !memcmp(m16, m32, 2) && !memcmp(m16 + 2, m32 + 4, 2) && !memcmp(m16 + 4, m32 + 8, 2) &&
                 !memcmp(m16 + 14, m32 + 28, 80) && m16[94] == 0xa5;
        for (int j = 6; j < 14; j++) ok &= m16[j] == 0;
        ok &= !memcmp(&a.fpu, &b.fpu, sizeof a.fpu);
        check(ok, "fnsave (o16) layout");
        emu_setup(&a, &s);
        emu_exec(&a, (const uint8_t[]){0x66, 0xdd, 0x23}, 3, 0x2200);
        emu_setup(&b, &s);
        emu_exec(&b, (const uint8_t[]){0xdd, 0x23}, 2, 0x2400);
        check(!memcmp(&a.fpu, &b.fpu, sizeof a.fpu), "frstor (o16) restores what fnsave (o16) saved");

        emu_setup(&a, &s);
        b = a;
        memset(m16, 0xa5, 128);
        emu_exec(&a, (const uint8_t[]){0x66, 0xd9, 0x33}, 3, 0x2200);
        emu_exec(&b, (const uint8_t[]){0xd9, 0x33}, 2, 0x2400);
        ok = !memcmp(m16, m32, 2) && !memcmp(m16 + 2, m32 + 4, 2) && !memcmp(m16 + 4, m32 + 8, 2) && m16[14] == 0xa5;
        ok &= !memcmp(&a.fpu, &b.fpu, sizeof a.fpu);
        check(ok, "fnstenv (o16) layout");
        rand_env_image(m16, 1);
        memcpy(m32, m16, 2);
        memcpy(m32 + 4, m16 + 2, 2);
        memcpy(m32 + 8, m16 + 4, 2);
        emu_exec(&a, (const uint8_t[]){0x66, 0xd9, 0x23}, 3, 0x2200);
        emu_exec(&b, (const uint8_t[]){0xd9, 0x23}, 2, 0x2400);
        check(!memcmp(&a.fpu, &b.fpu, sizeof a.fpu), "fldenv (o16) matches fldenv");
    }
}

static void test_undefined(void)
{
    static const uint8_t enc[][2] = {
        {0xd9, 0x0b}, {0xd9, 0xd1}, {0xd9, 0xd7}, {0xd9, 0xe2}, {0xd9, 0xe3}, {0xd9, 0xe6}, {0xd9, 0xe7}, {0xd9, 0xef},
        {0xda, 0xe8}, {0xda, 0xea}, {0xda, 0xe0}, {0xda, 0xf0}, {0xda, 0xf8}, {0xdb, 0xe5}, {0xdb, 0xe6}, {0xdb, 0xe7},
        {0xdb, 0xf8}, {0xdb, 0xff}, {0xdb, 0x23}, {0xdb, 0x33}, {0xdd, 0x2b}, {0xdd, 0xf0}, {0xdd, 0xf8}, {0xdd, 0xff},
        {0xde, 0xd8}, {0xde, 0xda}, {0xdf, 0xe1}, {0xdf, 0xe7}, {0xdf, 0xf8}, {0xdf, 0xff},
    };
    struct state s;
    for (unsigned j = 0; j < sizeof enc / sizeof enc[0]; j++) {
        init_state(&s, 3);
        run_case("undefined encodings", enc[j], 2, &s, &O_EXACT);
    }
}

static void check(int cond, const char *what)
{
    struct stat *st = stat_for("emulator-only checks");
    st->cases++;
    total_cases++;
    if (!cond) {
        st->fails++;
        total_fails++;
        printf("FAIL API: %s\n", what);
    }
}

/*
 * Documented x87 behaviour that Rosetta does not reproduce (see RS_*), pinned
 * here so the emulator cannot drift to Rosetta's behaviour unnoticed.
 */
static void test_documented(void)
{
    static struct icpu c;
    uint8_t *m = guest + 0x2200;
    memset(&c, 0, sizeof c);
    x87_reset(&c.fpu);
    c.fpu.cw = 0x0372;
    c.fpu.sw = 0x0001;
    emu_exec(&c, (const uint8_t[]){0xdd, 0x3b}, 2, 0x2200);
    check((m[0] | m[1] << 8) == 0x8081, "ES/B summarise an unmasked pending exception");
    emu_exec(&c, (const uint8_t[]){0xd9, 0x33}, 2, 0x2200);
    check((m[0] | m[1] << 8) == 0x0372 && c.fpu.cw == 0x037f, "fnstenv masks all exceptions after storing");
    check(m[2] == 0xff && m[3] == 0xff && (m[4] | m[5] << 8) == 0x8081, "fnstenv reserved halves and sw");

    x87_reset(&c.fpu);
    for (int k = 0; k < 8; k++) x87_push(&c, k + 1);
    memset(m, 0, 10);
    m[0] = 0x42;
    emu_exec(&c, (const uint8_t[]){0xdf, 0x23}, 2, 0x2200);
    check((c.fpu.sw & 0x241) == 0x241 && bits(x87_st0(&c)) == 0xfff8000000000000ull, "fbld stack overflow");

    x87_reset(&c.fpu);
    x87_push(&c, 0x1.1234567p+40);
    x87_push(&c, 0x1.fedcba9876543p+103);
    emu_exec(&c, (const uint8_t[]){0xd9, 0xf5}, 2, 0);
    check(x87_st0(&c) == remainder(0x1.fedcba9876543p+103, 0x1.1234567p+40) && !(c.fpu.sw & X87_C2),
          "fprem1 with exponent difference 63 is the IEEE remainder");

    x87_reset(&c.fpu);
    x87_push(&c, INFINITY);
    emu_exec(&c, (const uint8_t[]){0xd9, 0xf0}, 2, 0);
    check(x87_st0(&c) == INFINITY, "f2xm1(+inf) = +inf");
    x87_reset(&c.fpu);
    x87_push(&c, -INFINITY);
    emu_exec(&c, (const uint8_t[]){0xd9, 0xf0}, 2, 0);
    check(x87_st0(&c) == -1.0, "f2xm1(-inf) = -1");

    x87_reset(&c.fpu);
    x87_push(&c, dbl(0x7ff8000000001234ull));
    emu_exec(&c, (const uint8_t[]){0xd8, 0xc1}, 2, 0);
    check(bits(x87_st0(&c)) == 0xfff8000000000000ull && (c.fpu.sw & 0x41) == 0x41, "stack fault writes indefinite");

    x87_reset(&c.fpu);
    x87_push(&c, 1.0);
    x87_push(&c, 0.0);
    memset(m, 0, 28);
    m[0] = 0x7f;
    m[1] = 0x03;
    m[5] = 6 << 3;
    m[8] = 0xff;
    m[9] = 0x0f;
    emu_exec(&c, (const uint8_t[]){0xd9, 0x23}, 2, 0x2200);
    emu_exec(&c, (const uint8_t[]){0xd9, 0x33}, 2, 0x2200);
    check((m[8] | m[9] << 8) == 0x1fff, "fldenv keeps only emptiness from the tag word");
}

static void test_api(void)
{
    static struct icpu c;
    memset(&c, 0, sizeof c);
    x87_reset(&c.fpu);
    check(c.fpu.cw == 0x037f && c.fpu.sw == 0 && c.fpu.top == 0 && c.fpu.empty == 0xff, "reset state");
    check(bits(x87_st0(&c)) == 0xfff8000000000000ull, "st0 of empty stack is indefinite");
    x87_push(&c, 1.5);
    x87_push(&c, -2.25);
    check(c.fpu.top == 6 && c.fpu.empty == 0x3f, "two pushes");
    check(x87_st0(&c) == -2.25, "st0 after push");
    check(x87_pop(&c) == -2.25 && x87_pop(&c) == 1.5, "pop order");
    check(c.fpu.top == 0 && c.fpu.empty == 0xff && c.fpu.sw == 0, "balanced");
    check(bits(x87_pop(&c)) == 0xfff8000000000000ull && (c.fpu.sw & 0x41) == 0x41 && c.fpu.top == 1, "pop underflow");
    x87_reset(&c.fpu);
    for (int k = 0; k < 9; k++) x87_push(&c, k);
    check((c.fpu.sw & 0x241) == 0x241 && bits(x87_st0(&c)) == 0xfff8000000000000ull, "push overflow");
    uint8_t b[10];
    double_to_f80(3.0, b);
    check(f80_to_double(b) == 3.0, "f80 round trip");
    test_documented();
}

int main(int argc, char **argv)
{
    for (int k = 1; k < argc; k++) {
        if (!strcmp(argv[k], "--record") && k + 1 < argc) {
            if (strcmp(argv[++k], "-")) {
                record_file = fopen(argv[k], "wb");
            } else {
                record_file = fdopen(dup(1), "wb");
                dup2(2, 1);
            }
        } else if (!strcmp(argv[k], "--replay") && k + 1 < argc) {
            replay_file = strcmp(argv[++k], "-") ? fopen(argv[k], "rb") : stdin;
        }
        else if (!strcmp(argv[k], "--sample") && k + 1 < argc) sample_every = (unsigned)atoi(argv[++k]);
        else if (!strcmp(argv[k], "--forms") && k + 1 < argc) {
            if (!(forms_file = fopen(argv[++k], "w"))) {
                perror(argv[k]);
                return 2;
            }
        }
        else if (!strcmp(argv[k], "-v") && k + 1 < argc) verbose_limit = atoi(argv[++k]);
        else {
            fprintf(stderr, "usage: %s [--record FILE|- [--sample N] | --replay FILE|-] [-v N] [--forms FILE]\n", argv[0]);
            return 2;
        }
    }
#if !defined(__x86_64__)
    if (!replay_file) {
        fprintf(stderr, "this build has no x87; run the x86_64 build with --record first, then --replay\n");
        return 2;
    }
#else
    jit = mmap(NULL, 1 << 20, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANON, -1, 0);
    if (jit == MAP_FAILED) {
        perror("mmap");
        return 2;
    }
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_signal;
    sigaction(SIGILL, &sa, NULL);
    sigaction(SIGFPE, &sa, NULL);
    sigaction(SIGSEGV, &sa, NULL);
    sigaction(SIGBUS, &sa, NULL);
    __asm__ volatile("fninit");
#endif
    gmem_base = gmem_low = guest;
    static const char magic[8] = "x87rec1", sampled_magic[8] = "x87rec2";
    char got[8];
    if (record_file) {
        fwrite(sample_every > 1 ? sampled_magic : magic, 8, 1, record_file);
        if (sample_every > 1) fwrite(&sample_every, 4, 1, record_file);
    }
    if (replay_file) {
        if (fread(got, 8, 1, replay_file) != 1) got[0] = 0;
        if (!memcmp(got, sampled_magic, 8)) {
            if (fread(&sample_every, 4, 1, replay_file) != 1) sample_every = 0;
        } else if (memcmp(got, magic, 8)) {
            sample_every = 0;
        }
        if (!sample_every) {
            fprintf(stderr, "not an x87 replay file\n");
            return 2;
        }
    }

    test_conversions();
    test_loads();
    test_stores();
    test_constants();
    test_arith();
    test_compares();
    test_stack();
    test_unary();
    test_transcendental();
    test_fprem();
    test_control();
    test_control16();
    test_undefined();
    test_api();

    printf("\n%-28s %8s %6s %7s %7s %7s %8s %7s\n", "instruction", "cases", "fail", "1ulp", ">1ulp", "range",
           "max ulp", "rosetta");
    long trs = 0, tbig = 0, t1 = 0;
    for (int k = 0; k < nstats; k++) {
        printf("%-28s %8ld %6ld %7ld %7ld %7ld %8d %7ld\n", stats[k].name, stats[k].cases, stats[k].fails,
               stats[k].ulp1, stats[k].ulpbig, stats[k].rangeulp, stats[k].maxulp, stats[k].rosetta);
        trs += stats[k].rosetta;
        tbig += stats[k].ulpbig;
        t1 += stats[k].ulp1;
    }
    printf("\n%ld cases, %ld failures, %ld within 1 ulp, %ld beyond 1 ulp (transcendental), %ld known Rosetta deviations\n",
           total_cases, total_fails, t1, tbig, trs);
    if (record_file) fclose(record_file);
    if (replay_file && fgetc(replay_file) != EOF) {
        fprintf(stderr, "replay file has unread records: it was recorded by a different test build\n");
        return 2;
    }
    return total_fails ? 1 : 0;
}
