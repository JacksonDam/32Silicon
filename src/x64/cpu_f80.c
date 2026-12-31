#include "cpu.h"

double f80_to_double(struct f80 v) { (void)v; return 0; }
struct f80 f80_from_double(double v) { (void)v; return (struct f80){0, 0}; }
void x87_reset(struct xengine *e) { e->cw = 0x37f; e->empty = 0xff; }
void x87_push(struct xengine *e, struct f80 v) { e->top = (e->top - 1) & 7; e->st[e->top] = v; }
struct f80 x87_pop(struct xengine *e) { struct f80 v = e->st[e->top]; e->top = (e->top + 1) & 7; return v; }
void x64_x87(struct x64_cpu *c, const struct xinsn *i) { (void)i; x64_raise(c, X_EXC_UD); }
