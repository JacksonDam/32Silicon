/* Integer instructions exec() runs that the arm64 translator does inline: flag moves, bit tests and
   scans, double shifts, locked read-modify-writes, 8- and 16-bit shifts and moves.
   jit_arm64.h includes this file. Each one stores eflags and the lazy fields as exec() leaves them. */

static inline uint32_t a_ldop_al(unsigned opc, unsigned rs, unsigned rt, unsigned rn)
{
    return 0xB8E00000u | rs << 16 | opc << 12 | rn << 5 | rt;
}
enum { LD_ADD = 0, LD_CLR = 1, LD_EOR = 2, LD_SET = 3 };
static inline uint32_t a_casal(unsigned rs, unsigned rt, unsigned rn) { return 0x88E0FC00u | rs << 16 | rn << 5 | rt; }
static inline uint32_t a_casal64(unsigned rs, unsigned rt, unsigned rn) { return 0xC8E0FC00u | rs << 16 | rn << 5 | rt; }
static inline uint32_t a_extr(unsigned rd, unsigned rn, unsigned rm, unsigned lsb) { return 0x13800000u | rm << 16 | lsb << 10 | rn << 5 | rd; }

/* the lazy flags folded into eflags, as interp_flags() does */
static void j_materialize(struct jctx *j)
{
    if (j->fk == FK_EFL) return;
    j_lz_use(j);
    jw(j, a_ldst(2, 1, 0, JX, COFS(lf_word)));
    uint32_t *skip = j->p;
    jw(j, a_cbz(0, 0, 0));
    j_count_helper(j, 3);
    j_glue_keep(j, jit_stub_pure, (uint64_t)(uintptr_t)jit_flags_helper);
    *skip = a_cbz(0, jdist(skip, j->p), 0);
    j->nzcv = 0;
    j->fk = FK_EFL;
}

/* eflags bit 0 becomes w(src) bit 0 */
static void j_set_cf(struct jctx *j, unsigned src)
{
    jw(j, a_ldst(2, 1, 7, JX, COFS(eflags)));
    jw(j, a_bfm(0, BF_BFM, 7, src, 0, 0));
    jw(j, a_ldst(2, 0, 7, JX, COFS(eflags)));
}

/* bt, bts, btr and btc with 32-bit operands */
static int j_bt(struct jctx *j, const struct insn *in)
{
    unsigned op = in->op, kind, ea = 0;
    int imm = op == 0x1ba, mem = in->mod != 3;
    uint32_t enc = 0;
    if (in->pfx & PFX_66) return 0;
    if (imm) {
        if (in->reg < 4) return 0;
        kind = in->reg - 4;
    } else {
        kind = op == 0x1a3 ? 0 : op == 0x1ab ? 1 : op == 0x1b3 ? 2 : 3;
    }
    if (mem && (in->seg == S_FS || in->seg == S_GS)) return 0;
    uint16_t after = j_live_after(j);
    int cf_only = !(after & ~F_CF);
    if (!cf_only) j_materialize(j);
    unsigned A = 0;
    if (mem) {
        ea = j_ea_insn(j, in);
        if (!imm) {
            jw(j, a_bfm(0, BF_SBFM, 5, JG(in->reg), 5, 31));
            jw(j, a_addr(0, AS_ADD, 17, ea, 5, SH_LSL, 2));
            ea = 17;
        }
        j_ld(j, 2, 1, 0, ea);
    } else {
        A = JG(in->rm);
    }
    unsigned V = mem ? 0 : A;
    if (imm) {
        unsigned n = in->imm & 31;
        jw(j, a_bfm(0, BF_UBFM, 6, V, n, n));
        if (kind) {
            bitmask_enc(1u << n, 0, &enc);
            static const unsigned lop[4] = {0, LG_ORR, LG_AND, LG_EOR};
            if (kind == 2) {
                bitmask_enc(~(1u << n), 0, &enc);
            }
            jw(j, a_logi(0, lop[kind], 2, V, enc));
        }
    } else {
        bitmask_enc(31, 0, &enc);
        jw(j, a_logi(0, LG_AND, 5, JG(in->reg), enc));
        jw(j, a_shv(0, 1, 6, V, 5));
        bitmask_enc(1, 0, &enc);
        jw(j, a_logi(0, LG_AND, 6, 6, enc));
        if (kind) {
            jw(j, a_movw(0, A_MOVZ, 4, 1, 0));
            jw(j, a_shv(0, 0, 4, 4, 5));
            if (kind == 1) jw(j, a_logr(0, LG_ORR, 0, 2, V, 4, 0, 0));
            else if (kind == 2) jw(j, a_logr(0, LG_AND, 1, 2, V, 4, 0, 0));
            else jw(j, a_logr(0, LG_EOR, 0, 2, V, 4, 0, 0));
        }
    }
    if (kind) {
        if (mem) j_st(j, 2, 2, ea);
        else jw(j, a_mov(0, A, 2));
    }
    if (!cf_only) j_set_cf(j, 6);
    if (!cf_only) {
        j->fk = FK_EFL;
        j->nzcv = 0;
    } else if (after) {
        jw(j, a_addr(0, AS_SUBS, 7, JZR, 6, 0, 0));
        j_lazy(j, LF_SUB, 4, 7, JZR);
        j->fk = FK_SUB;
        j->fsz = 4;
        j->nzcv = 1;
    }
    return 1;
}

/* bsf and bsr with 32-bit operands */
static int j_bsf(struct jctx *j, const struct insn *in)
{
    uint32_t enc = 0;
    if (in->pfx & PFX_66) return 0;
    int mem = in->mod != 3;
    if (mem && (in->seg == S_FS || in->seg == S_GS)) return 0;
    j_materialize(j);
    unsigned V;
    if (mem) {
        j_ld(j, 2, 1, 0, j_ea_insn(j, in));
        V = 0;
    } else {
        V = JG(in->rm);
    }
    jw(j, a_ldst(2, 1, 1, JX, COFS(eflags)));
    uint32_t *zero = j->p;
    jw(j, a_cbz(0, 0, V));
    if (in->op == 0x1bc) {
        jw(j, a_rbit(2, V));
        jw(j, a_clz(2, 2));
    } else {
        jw(j, a_clz(2, V));
        bitmask_enc(31, 0, &enc);
        jw(j, a_logi(0, LG_EOR, 2, 2, enc));
    }
    jw(j, a_mov(0, JG(in->reg), 2));
    bitmask_enc(~F_ZF, 0, &enc);
    jw(j, a_logi(0, LG_AND, 1, 1, enc));
    uint32_t *done = j->p;
    jw(j, a_b(0));
    *zero = a_cbz(0, jdist(zero, j->p), V);
    bitmask_enc(F_ZF, 0, &enc);
    jw(j, a_logi(0, LG_ORR, 1, 1, enc));
    *done = a_b(jdist(done, j->p));
    jw(j, a_ldst(2, 0, 1, JX, COFS(eflags)));
    j->fk = FK_EFL;
    j->nzcv = 0;
    return 1;
}

/* shld and shrd with 32-bit operands, by an immediate or by cl */
static int j_shld(struct jctx *j, const struct insn *in)
{
    unsigned op = in->op, ea = 0;
    int right = op >= 0x1ac, by_cl = op == 0x1a5 || op == 0x1ad, mem = in->mod != 3;
    uint32_t enc = 0;
    if (in->pfx & PFX_66) return 0;
    if (mem && (in->seg == S_FS || in->seg == S_GS)) return 0;
    unsigned D = mem ? 0 : JG(in->rm), S = JG(in->reg);
    if (mem) {
        ea = j_ea_insn(j, in);
        j_ld(j, 2, 1, 0, ea);
    }
    int quiet = !j_live_after(j);
    if (!by_cl) {
        unsigned n = in->imm & 31;
        if (!n) return 1;
        if (quiet) {
            jw(j, right ? a_extr(2, S, D, n) : a_extr(2, D, S, 32 - n));
            if (mem) j_st(j, 2, 2, ea);
            else jw(j, a_mov(0, D, 2));
            return 1;
        }
        if (!right) {
            jw(j, a_extr(2, D, S, 32 - n));
            jw(j, a_bfm(0, BF_UBFM, 3, D, 32 - n, 32 - n));
        } else {
            jw(j, a_extr(2, S, D, n));
            jw(j, a_bfm(0, BF_UBFM, 3, D, n - 1, n - 1));
        }
        jw(j, a_logr(0, LG_EOR, 0, 4, 2, D, 0, 0));
        jw(j, a_bfm(0, BF_UBFM, 4, 4, 31, 31));
        jw(j, a_logr(0, LG_ORR, 0, 3, 3, 4, SH_LSL, 11));
        if (mem) j_st(j, 2, 2, ea);
        j_szp(j);
        if (!mem) jw(j, a_mov(0, D, 2));
        return 1;
    }
    bitmask_enc(31, 0, &enc);
    jw(j, a_logi(0, LG_AND, 5, JG(R_ECX), enc));
    uint32_t *skip = j->p;
    jw(j, a_cbz(0, 0, 5));
    jw(j, a_movw(0, A_MOVZ, 6, 32, 0));
    jw(j, a_addr(0, AS_SUB, 6, 6, 5, 0, 0));
    if (quiet) {
        jw(j, a_shv(0, right ? 1 : 0, 2, D, 5));
        jw(j, a_shv(0, right ? 0 : 1, 7, S, 6));
        jw(j, a_logr(0, LG_ORR, 0, 2, 2, 7, 0, 0));
        if (mem) j_st(j, 2, 2, ea);
        else jw(j, a_mov(0, D, 2));
        *skip = a_cbz(0, jdist(skip, j->p), 5);
        return 1;
    }
    if (!right) {
        jw(j, a_shv(0, 0, 2, D, 5));
        jw(j, a_shv(0, 1, 7, S, 6));
        jw(j, a_logr(0, LG_ORR, 0, 2, 2, 7, 0, 0));
        jw(j, a_shv(0, 1, 3, D, 6));
    } else {
        jw(j, a_shv(0, 1, 2, D, 5));
        jw(j, a_shv(0, 0, 7, S, 6));
        jw(j, a_logr(0, LG_ORR, 0, 2, 2, 7, 0, 0));
        jw(j, a_addi(0, AS_SUB, 7, 5, 1, 0));
        jw(j, a_shv(0, 1, 3, D, 7));
    }
    bitmask_enc(1, 0, &enc);
    jw(j, a_logi(0, LG_AND, 3, 3, enc));
    jw(j, a_logr(0, LG_EOR, 0, 4, 2, D, 0, 0));
    jw(j, a_bfm(0, BF_UBFM, 4, 4, 31, 31));
    jw(j, a_logr(0, LG_ORR, 0, 3, 3, 4, SH_LSL, 11));
    j->lz_skip[j->uop_index] = 0;
    if (mem) j_st(j, 2, 2, ea);
    j_szp(j);
    if (!mem) jw(j, a_mov(0, D, 2));
    *skip = a_cbz(0, jdist(skip, j->p), 5);
    j->fk = FK_UNKNOWN;
    return 1;
}

/* shl, shr and sar of 8- and 16-bit operands by an immediate (or 1) */
static int j_shift_small(struct jctx *j, const struct insn *in)
{
    unsigned op = in->op, kind = in->reg, ea = 0;
    unsigned sz = (op & 1) ? 2 : 1, bits = 8 * sz;
    int mem = in->mod != 3;
    if ((op & 1) != !!(in->pfx & PFX_66)) return 0;
    if (op != 0xc0 && op != 0xc1 && op != 0xd0 && op != 0xd1) return 0;
    if (kind < 4) return 0;
    if (mem && (in->seg == S_FS || in->seg == S_GS)) return 0;
    unsigned n = (op <= 0xc1 ? in->imm : 1) & 31, msz = sz == 2 ? 1 : 0;
    uint32_t enc = 0;
    if (mem) {
        ea = j_ea_insn(j, in);
        j_ld(j, msz, 1, 0, ea);
    } else {
        j_greg(j, 0, in->rm, sz);
    }
    if (!n) return 1;
    bitmask_enc(MASK(sz), 0, &enc);
    switch (kind) {
    case 4:
    case 6:
        jw(j, a_bfm(0, BF_UBFM, 2, 0, (32 - n) & 31, 31 - n));
        jw(j, a_logi(0, LG_AND, 2, 2, enc));
        if (n <= bits) jw(j, a_bfm(0, BF_UBFM, 3, 0, bits - n, bits - n));
        else jw(j, a_movw(0, A_MOVZ, 3, 0, 0));
        jw(j, a_bfm(0, BF_UBFM, 4, 2, bits - 1, bits - 1));
        jw(j, a_logr(0, LG_EOR, 0, 4, 4, 3, 0, 0));
        jw(j, a_logr(0, LG_ORR, 0, 3, 3, 4, SH_LSL, 11));
        break;
    case 5:
        jw(j, a_bfm(0, BF_UBFM, 2, 0, n, 31));
        if (n <= bits) jw(j, a_bfm(0, BF_UBFM, 3, 0, n - 1, n - 1));
        else jw(j, a_movw(0, A_MOVZ, 3, 0, 0));
        jw(j, a_bfm(0, BF_UBFM, 4, 0, bits - 1, bits - 1));
        jw(j, a_logr(0, LG_ORR, 0, 3, 3, 4, SH_LSL, 11));
        break;
    default: {
        unsigned nn = n >= bits ? bits - 1 : n;
        jw(j, a_bfm(0, BF_SBFM, 5, 0, 0, bits - 1));
        jw(j, a_bfm(0, BF_SBFM, 2, 5, nn, 31));
        jw(j, a_logi(0, LG_AND, 2, 2, enc));
        jw(j, a_bfm(0, BF_UBFM, 3, 5, n >= bits ? 31 : n - 1, n >= bits ? 31 : n - 1));
        break;
    }
    }
    if (mem) j_st(j, msz, 2, ea);
    j_szp_sz(j, sz);
    if (!mem) j_sreg(j, in->rm, sz, 2);
    return 1;
}

/* neg and not of a 32-bit memory operand, and of 8-bit operands */
static int j_negnot(struct jctx *j, const struct insn *in)
{
    unsigned op = in->op, sz = op == 0xf7 ? 4 : 1, ea = 0;
    int mem = in->mod != 3;
    if (in->reg != 2 && in->reg != 3) return 0;
    if (op != 0xf6 && op != 0xf7) return 0;
    if (in->pfx & PFX_66) return 0;
    if (sz == 4 && !mem) return 0;
    if (mem && (in->seg == S_FS || in->seg == S_GS)) return 0;
    unsigned msz = sz == 4 ? 2 : 0;
    if (mem) {
        ea = j_ea_insn(j, in);
        j_ld(j, msz, 1, 0, ea);
    } else {
        j_greg(j, 0, in->rm, sz);
    }
    uint32_t enc = 0;
    bitmask_enc(MASK(sz), 0, &enc);
    if (in->reg == 2) {
        jw(j, a_logr(0, LG_ORR, 1, 2, JZR, 0, 0, 0));
    } else {
        jw(j, a_addr(0, AS_SUB, 2, JZR, 0, 0, 0));
    }
    if (sz != 4) jw(j, a_logi(0, LG_AND, 2, 2, enc));
    if (mem) j_st(j, msz, 2, ea);
    if (in->reg == 3) {
        j_lazy(j, LF_SUB, sz, 2, JZR);
        j->fk = FK_SUB;
        j->fsz = sz;
        j->nzcv = 0;
    }
    if (!mem) j_sreg(j, in->rm, sz, 2);
    return 1;
}

/* rep movs and rep stos forwards over at most 16 elements, one element at a time; the rest run the handler */
static int j_rep(struct jctx *j, const struct uop *u, uop_fn *fn)
{
    const struct insn *in = &u->in;
    unsigned op = in->op, sz = (op & 1) ? ((in->pfx & PFX_66) ? 2 : 4) : 1, msz = sz == 4 ? 2 : sz == 2 ? 1 : 0;
    int movs = op <= 0xa5;
    uint32_t enc = 0;
    if (in->pfx & (PFX_LOCK | PFX_67 | PFX_F2)) return 0;
    if (in->seg == S_FS || in->seg == S_GS) return 0;
    unsigned k = j_cold(j, u, fn, 0);
    uint32_t *done = j->p;
    jw(j, a_cbz(0, 0, JG(R_ECX)));
    jw(j, a_ldst(2, 1, 0, JX, COFS(eflags)));
    bitmask_enc(F_DF, 0, &enc);
    jw(j, a_logi(0, LG_ANDS, JZR, 0, enc));
    j_cold_br(j, k, CNE);
    jw(j, a_addi(0, AS_SUBS, JZR, JG(R_ECX), 16, 0));
    j_cold_br(j, k, CHI);
    uint32_t *loop = j->p;
    if (movs) {
        j_ld_plain(j, msz, 1, 1, JG(R_ESI));
        j_st_plain(j, msz, 1, JG(R_EDI));
        jw(j, a_addi(0, AS_ADD, JG(R_ESI), JG(R_ESI), sz, 0));
    } else {
        j_st_plain(j, msz, JG(R_EAX), JG(R_EDI));
    }
    jw(j, a_addi(0, AS_ADD, JG(R_EDI), JG(R_EDI), sz, 0));
    jw(j, a_addi(0, AS_SUB, JG(R_ECX), JG(R_ECX), 1, 0));
    jw(j, a_cbz(1, jdist(j->p, loop), JG(R_ECX)));
    *done = a_cbz(0, jdist(done, j->p), JG(R_ECX));
    j->nzcv = 0;
    j_cold_resume(j, k);
    return 1;
}

/* repe cmps, repne scas and repe scas forwards. After 32 elements the handler goes on from where the registers are.
   A fault handler sees the flags from before the instruction, as Intel's manual says.
   With ecx 0 the flags stay what they were, which only the interpreter can carry on with. */
static int j_rep_compare(struct jctx *j, const struct uop *u, uop_fn *fn)
{
    const struct insn *in = &u->in;
    unsigned op = in->op, sz = (op & 1) ? ((in->pfx & PFX_66) ? 2 : 4) : 1, msz = sz == 4 ? 2 : sz == 2 ? 1 : 0;
    int cmps = op <= 0xa7, equal = (in->pfx & PFX_F2) != 0;
    uint32_t enc = 0;
    if ((in->pfx & (PFX_LOCK | PFX_67)) || (cmps && equal) || in->seg == S_FS || in->seg == S_GS) return 0;
    unsigned before = j_cold(j, u, NULL, 3), k = j_cold(j, u, fn, 0);
    jw(j, a_addi(0, AS_SUBS, JZR, JG(R_ECX), 0, 0));
    j_cold_br(j, before, CEQ);
    jw(j, a_ldst(2, 1, 0, JX, COFS(eflags)));
    bitmask_enc(F_DF, 0, &enc);
    jw(j, a_logi(0, LG_ANDS, JZR, 0, enc));
    j_cold_br(j, before, CNE);
    if (!cmps) {
        if (sz == 4) {
            jw(j, a_mov(0, 0, JG(R_EAX)));
        } else {
            jw(j, a_bfm(0, BF_UBFM, 0, JG(R_EAX), 0, 8 * sz - 1));
        }
    }
    jw(j, a_movw(0, A_MOVZ, 3, 32, 0));
    uint32_t *loop = j->p;
    if (cmps) j_ld_plain(j, msz, 1, 0, JG(R_ESI));
    j_ld_plain(j, msz, 1, 1, JG(R_EDI));
    if (cmps) jw(j, a_addi(0, AS_ADD, JG(R_ESI), JG(R_ESI), sz, 0));
    jw(j, a_addi(0, AS_ADD, JG(R_EDI), JG(R_EDI), sz, 0));
    jw(j, a_addi(0, AS_SUB, JG(R_ECX), JG(R_ECX), 1, 0));
    jw(j, a_addr(0, AS_SUBS, JZR, 0, 1, 0, 0));
    uint32_t *out = j->p;
    jw(j, a_bcond(0, equal ? CEQ : CNE));
    uint32_t *end = j->p;
    jw(j, a_cbz(0, 0, JG(R_ECX)));
    jw(j, a_addi(0, AS_SUBS, 3, 3, 1, 0));
    jw(j, a_bcond(jdist(j->p, loop), CNE));
    j_cold_br(j, k, CEQ);
    *out = a_bcond(jdist(out, j->p), equal ? CEQ : CNE);
    *end = a_cbz(0, jdist(end, j->p), JG(R_ECX));
    jw(j, a_addr(0, AS_SUB, 2, 0, 1, 0, 0));
    if (sz != 4) jw(j, a_bfm(0, BF_UBFM, 2, 2, 0, 8 * sz - 1));
    j_lazy(j, LF_SUB, sz, 2, 0);
    j->fk = FK_SUB;
    j->fsz = sz;
    j->nzcv = 0;
    j_cold_resume(j, k);
    return 1;
}

static int j_xchg_mem(struct jctx *j, const struct uop *u, uop_fn *fn)
{
    const struct insn *in = &u->in;
    uint32_t enc = 0;
    if (in->seg == S_FS || in->seg == S_GS) return 0;
    unsigned k = j_cold(j, u, fn, 0);
    unsigned ea = j_ea_insn(j, in);
    bitmask_enc(3, 0, &enc);
    jw(j, a_logi(0, LG_ANDS, JZR, ea, enc));
    j_cold_br(j, k, CNE);
    j->nzcv = 0;
    jw(j, a_add_uxtw(17, JMB, ea));
    jw(j, a_mov(0, 1, JG(in->reg)));
    jw(j, 0xB8E08000u | 1u << 16 | 17u << 5 | JG(in->reg));
    j_cold_resume(j, k);
    return 1;
}

/* moves to and from memory through fs and gs */
static int j_seg_move(struct jctx *j, const struct insn *in)
{
    unsigned op = in->op, sz = (op & 1) ? ((in->pfx & PFX_66) ? 2 : 4) : 1, msz = sz == 4 ? 2 : sz - 1, ea;
    int moffs = op >= 0xa0 && op <= 0xa3, load = moffs ? op < 0xa2 : op == 0x8a || op == 0x8b, k = moffs ? R_EAX : in->reg;
    if ((in->seg != S_FS && in->seg != S_GS) || (in->pfx & PFX_67) || (!moffs && in->mod == 3)) return 0;
    if (!moffs && op != 0x88 && op != 0x89 && op != 0x8a && op != 0x8b && ((op != 0xc6 && op != 0xc7) || in->reg)) return 0;
    if (moffs) {
        j_mov32(j, 17, in->imm);
        ea = 17;
    } else {
        ea = j_ea_insn(j, in);
    }
    jw(j, a_ldst(2, 1, 1, JX, COFS(seg_base) + 4u * in->seg));
    jw(j, a_addr(0, AS_ADD, 17, ea, 1, 0, 0));
    if (load) {
        j_ld(j, msz, 1, 0, 17);
        j_sreg(j, (unsigned)k, sz, 0);
        return 1;
    }
    if (op == 0xc6 || op == 0xc7) j_mov32(j, 0, in->imm);
    else j_greg(j, 0, (unsigned)k, sz);
    j_st(j, msz, 0, 17);
    return 1;
}

/* movs without a prefix, forwards */
static int j_movs(struct jctx *j, const struct uop *u, uop_fn *fn)
{
    const struct insn *in = &u->in;
    unsigned sz = (in->op & 1) ? ((in->pfx & PFX_66) ? 2 : 4) : 1, msz = sz == 4 ? 2 : sz - 1;
    uint32_t enc = 0;
    if ((in->pfx & PFX_67) || in->seg == S_FS || in->seg == S_GS) return 0;
    unsigned k = j_cold(j, u, fn, 0);
    jw(j, a_ldst(2, 1, 0, JX, COFS(eflags)));
    bitmask_enc(F_DF, 0, &enc);
    jw(j, a_logi(0, LG_ANDS, JZR, 0, enc));
    j_cold_br(j, k, CNE);
    j->nzcv = 0;
    j_ld(j, msz, 1, 0, JG(R_ESI));
    j_st(j, msz, 0, JG(R_EDI));
    jw(j, a_addi(0, AS_ADD, JG(R_ESI), JG(R_ESI), sz, 0));
    jw(j, a_addi(0, AS_ADD, JG(R_EDI), JG(R_EDI), sz, 0));
    j_cold_resume(j, k);
    return 1;
}

/* rcl and rcr of a register by one, where nothing reads the flags they leave: the steps of long shifts and divisions */
static int j_rotate_carry(struct jctx *j, const struct insn *in)
{
    if (in->mod != 3 || (in->pfx & PFX_66) || (j_live_from(j, j->uop_index + 1) & (F_CF | F_OF))) return 0;
    j_getcf(j, 0);
    if (in->reg == 3) jw(j, a_extr(JG(in->rm), 0, JG(in->rm), 1));
    else jw(j, a_logr(0, LG_ORR, 0, JG(in->rm), 0, JG(in->rm), SH_LSL, 1));
    return 1;
}

static int j_generic_more(struct jctx *j, const struct uop *u, uop_fn *fn)
{
    const struct insn *in = &u->in;
    unsigned op = in->op;
    uint32_t enc = 0;
    if (j_seg_move(j, in)) return 1;
    switch (op) {
    case 0x9b:
        return 1;
    case 0xa4: case 0xa5:
        return j_movs(j, u, fn);
    case 0x9e:
        j_materialize(j);
        jw(j, a_ldst(2, 1, 0, JX, COFS(eflags)));
        jw(j, a_bfm(0, BF_UBFM, 1, JG(R_EAX), 8, 15));
        j_mov32(j, 2, F_SF | F_ZF | F_AF | F_PF | F_CF);
        jw(j, a_logr(0, LG_AND, 1, 0, 0, 2, 0, 0));
        jw(j, a_logr(0, LG_AND, 0, 1, 1, 2, 0, 0));
        jw(j, a_logr(0, LG_ORR, 0, 0, 0, 1, 0, 0));
        jw(j, a_ldst(2, 0, 0, JX, COFS(eflags)));
        j->fk = FK_EFL;
        return 1;
    case 0x9f:
        j_materialize(j);
        jw(j, a_ldst(2, 1, 0, JX, COFS(eflags)));
        j_mov32(j, 1, 0xd5);
        jw(j, a_logr(0, LG_AND, 0, 0, 0, 1, 0, 0));
        bitmask_enc(2, 0, &enc);
        jw(j, a_logi(0, LG_ORR, 0, 0, enc));
        jw(j, a_bfm(0, BF_BFM, JG(R_EAX), 0, 24, 7));
        return 1;
    case 0xf5:
    case 0xf8:
    case 0xf9:
        j_materialize(j);
        jw(j, a_ldst(2, 1, 0, JX, COFS(eflags)));
        bitmask_enc(op == 0xf8 ? ~F_CF : F_CF, 0, &enc);
        jw(j, a_logi(0, op == 0xf8 ? LG_AND : op == 0xf9 ? LG_ORR : LG_EOR, 0, 0, enc));
        jw(j, a_ldst(2, 0, 0, JX, COFS(eflags)));
        return 1;
    case 0x1a3: case 0x1ab: case 0x1b3: case 0x1bb: case 0x1ba:
        return j_bt(j, in);
    case 0x1bc: case 0x1bd:
        return j_bsf(j, in);
    case 0x1a4: case 0x1a5: case 0x1ac: case 0x1ad:
        return j_shld(j, in);
    case 0xc0: case 0xc1: case 0xd0: case 0xd1:
        if (op == 0xd1 && (in->reg == 2 || in->reg == 3)) return j_rotate_carry(j, in);
        return j_shift_small(j, in);
    case 0xf6: case 0xf7:
        return j_negnot(j, in);
    case 0x89: case 0x8b:
        if (!(in->pfx & PFX_66) || in->mod != 3) return 0;
        if (op == 0x89) jw(j, a_bfm(0, BF_BFM, JG(in->rm), JG(in->reg), 0, 15));
        else jw(j, a_bfm(0, BF_BFM, JG(in->reg), JG(in->rm), 0, 15));
        return 1;
    case 0x87:
        if ((in->pfx & PFX_66) || in->mod == 3) return 0;
        return j_xchg_mem(j, u, fn);
    case 0x8f: {
        if ((in->pfx & PFX_66) || in->mod == 3 || in->base == R_ESP || in->seg == S_FS || in->seg == S_GS) return 0;
        unsigned ea = j_ea_insn(j, in);
        j_ld_plain(j, 2, 1, 2, JG(R_ESP));
        j_st(j, 2, 2, ea);
        jw(j, a_addi(0, AS_ADD, JG(R_ESP), JG(R_ESP), 4, 0));
        return 1;
    }
    case 0x9c:
        if (in->pfx & PFX_66) return 0;
        j_materialize(j);
        jw(j, a_ldst(2, 1, 0, JX, COFS(eflags)));
        j_mov32(j, 1, 0x00fcffffu);
        jw(j, a_logr(0, LG_AND, 0, 0, 0, 1, 0, 0));
        bitmask_enc(2, 0, &enc);
        jw(j, a_logi(0, LG_ORR, 0, 0, enc));
        jw(j, a_addi(0, AS_SUB, 1, JG(R_ESP), 4, 0));
        j_st_plain(j, 2, 0, 1);
        jw(j, a_mov(0, JG(R_ESP), 1));
        return 1;
    case 0x9d:
        if ((in->pfx & PFX_66) || in->next != u->eip + 1) return 0;
        j_ld_plain(j, 2, 1, 0, JG(R_ESP));
        uint32_t *no_step = j->p;
        jw(j, a_tbz(0, 8, 0, 0));
        j_mov32(j, 1, STEP_ADDRESS);
        j_ld_plain(j, 2, 1, 1, 1);
        if (!j->fail) *no_step = a_tbz(0, 8, jdist(no_step, j->p), 0);
        jw(j, a_addi(0, AS_ADD, JG(R_ESP), JG(R_ESP), 4, 0));
        jw(j, a_ldst(2, 1, 1, JX, COFS(eflags)));
        j_mov32(j, 2, F_ARITH | F_DF | 0x40000u | F_ID);
        jw(j, a_logr(0, LG_AND, 1, 1, 1, 2, 0, 0));
        jw(j, a_logr(0, LG_AND, 0, 0, 0, 2, 0, 0));
        jw(j, a_logr(0, LG_ORR, 0, 1, 1, 0, 0, 0));
        j_mov32(j, 2, 0x2u | F_IF);
        jw(j, a_logr(0, LG_ORR, 0, 1, 1, 2, 0, 0));
        jw(j, a_ldst(2, 0, 1, JX, COFS(eflags)));
        jw(j, a_ldst(2, 0, JZR, JX, COFS(lf_word)));
        j->fk = FK_EFL;
        j->nzcv = 0;
        return 1;
    default:
        break;
    }
    if (op >= 0xb8 && op <= 0xbf && (in->pfx & PFX_66)) {
        jw(j, a_movw(0, A_MOVK, JG(op & 7), in->imm & 0xffffu, 0));
        return 1;
    }
    if (op >= 0x140 && op <= 0x14f && (in->pfx & PFX_66)) {
        int mem = in->mod != 3;
        if (mem && (in->seg == S_FS || in->seg == S_GS)) return 0;
        int cond = j_cond(j, op & 15);
        if (cond == JC_REG) jw(j, a_mov(0, 15, 0));
        unsigned S = JG(in->rm);
        if (mem) {
            j_ld(j, 1, 1, 0, j_ea_insn(j, in));
            S = 0;
        }
        if (cond == JC_ALWAYS) {
            jw(j, a_bfm(0, BF_BFM, JG(in->reg), S, 0, 15));
        } else if (cond != JC_NEVER) {
            if (cond == JC_REG) {
                jw(j, a_addi(0, AS_SUBS, JZR, 15, 0, 0));
                cond = CNE;
                j->nzcv = 0;
            }
            jw(j, a_csel(0, 0, 1, S, JG(in->reg), (unsigned)cond));
            jw(j, a_bfm(0, BF_BFM, JG(in->reg), 1, 0, 15));
        }
        return 1;
    }
    return 0;
}

/* lock cmpxchg8b of an aligned memory operand: one 64-bit casal; only ZF changes */
static int j_cmpxchg8b(struct jctx *j, const struct uop *u, uop_fn *fn)
{
    const struct insn *in = &u->in;
    uint32_t enc = 0;
    uint16_t after = j_live_after(j);
    int keep = (after & ~F_ZF) != 0;
    if (keep) j_materialize(j);
    unsigned k = j_cold(j, u, fn, 0);
    unsigned ea = j_ea_insn(j, in);
    bitmask_enc(7, 0, &enc);
    jw(j, a_logi(0, LG_ANDS, JZR, ea, enc));
    j_cold_br(j, k, CNE);
    jw(j, a_add_uxtw(17, JMB, ea));
    jw(j, a_mov(0, 2, JG(R_EAX)));
    jw(j, a_mov(0, 3, JG(R_EDX)));
    jw(j, a_logr(1, LG_ORR, 0, 2, 2, 3, SH_LSL, 32));
    jw(j, a_mov(1, 4, 2));
    jw(j, a_mov(0, 5, JG(R_EBX)));
    jw(j, a_mov(0, 6, JG(R_ECX)));
    jw(j, a_logr(1, LG_ORR, 0, 5, 5, 6, SH_LSL, 32));
    jw(j, a_casal64(2, 5, 17));
    jw(j, a_mov(0, JG(R_EAX), 2));
    jw(j, a_bfm(1, BF_UBFM, 3, 2, 32, 63));
    jw(j, a_mov(0, JG(R_EDX), 3));
    jw(j, a_addr(1, AS_SUBS, JZR, 2, 4, 0, 0));
    jw(j, a_csel(0, 1, 0, JZR, JZR, CNE));
    jw(j, a_ldst(2, 1, 1, JX, COFS(eflags)));
    jw(j, a_bfm(0, BF_BFM, 1, 0, 26, 0));
    jw(j, a_ldst(2, 0, 1, JX, COFS(eflags)));
    if (!keep) jw(j, a_ldst(2, 0, JZR, JX, COFS(lf_word)));
    j->fk = FK_EFL;
    j->nzcv = 0;
    j_cold_resume(j, k);
    return 1;
}

/* locked add, or, and, sub, xor, inc, dec, xadd and cmpxchg of an aligned 32-bit memory operand */
static int j_generic_lock(struct jctx *j, const struct uop *u, uop_fn *fn)
{
    const struct insn *in = &u->in;
    unsigned op = in->op, kind;
    int src_reg = 0, incdec = 0;
    uint32_t imm = 0;
    if (in->mod == 3 || (in->pfx & (PFX_66 | PFX_F2 | PFX_F3))) return 0;
    if (in->seg == S_FS || in->seg == S_GS) return 0;
    if (op < 0x40 && (op & 7) == 1 && (op >> 3) != 2 && (op >> 3) != 3 && (op >> 3) != 7) {
        kind = op >> 3;
        src_reg = 1;
    } else if ((op == 0x81 || op == 0x83) && in->reg != 2 && in->reg != 3 && in->reg != 7) {
        kind = in->reg;
        imm = op == 0x83 ? sext8(in->imm) : in->imm;
    } else if (op == 0xff && in->reg <= 1) {
        kind = 0;
        incdec = in->reg ? 2 : 1;
    } else if (op == 0x1c1) {
        kind = 8;
        src_reg = 1;
    } else if (op == 0x1b1) {
        kind = 9;
    } else if (op == 0x1c7 && in->reg == 1) {
        return j_cmpxchg8b(j, u, fn);
    } else {
        return 0;
    }
    unsigned k = j_cold(j, u, fn, 0);
    if (incdec) j_getcf(j, 15);
    unsigned ea = j_ea_insn(j, in);
    uint32_t enc = 0;
    bitmask_enc(3, 0, &enc);
    jw(j, a_logi(0, LG_ANDS, JZR, ea, enc));
    j_cold_br(j, k, CNE);
    j->nzcv = 0;
    jw(j, a_add_uxtw(17, JMB, ea));
    if (kind == 9) {
        jw(j, a_mov(0, 3, JG(R_EAX)));
        jw(j, a_mov(0, 0, 3));
        jw(j, a_casal(0, JG(in->reg), 17));
        jw(j, a_addr(0, AS_SUB, 2, 3, 0, 0, 0));
        j_lazy(j, LF_SUB, 4, 2, 3);
        jw(j, a_mov(0, JG(R_EAX), 0));
        j->fk = FK_SUB;
        j->fsz = 4;
        j_cold_resume(j, k);
        return 1;
    }
    if (src_reg) jw(j, a_mov(0, 1, JG(in->reg)));
    else if (incdec) j_mov32(j, 1, incdec == 1 ? 1 : 0xffffffffu);
    else j_mov32(j, 1, imm);
    switch (kind) {
    case 0:
    case 8:
        jw(j, a_ldop_al(LD_ADD, 1, 0, 17));
        jw(j, a_addr(0, AS_ADD, 2, 0, 1, 0, 0));
        break;
    case 5:
        jw(j, a_addr(0, AS_SUB, 3, JZR, 1, 0, 0));
        jw(j, a_ldop_al(LD_ADD, 3, 0, 17));
        jw(j, a_addr(0, AS_SUB, 2, 0, 1, 0, 0));
        break;
    case 1:
        jw(j, a_ldop_al(LD_SET, 1, 0, 17));
        jw(j, a_logr(0, LG_ORR, 0, 2, 0, 1, 0, 0));
        break;
    case 4:
        jw(j, a_logr(0, LG_ORR, 1, 3, JZR, 1, 0, 0));
        jw(j, a_ldop_al(LD_CLR, 3, 0, 17));
        jw(j, a_logr(0, LG_AND, 0, 2, 0, 1, 0, 0));
        break;
    default:
        jw(j, a_ldop_al(LD_EOR, 1, 0, 17));
        jw(j, a_logr(0, LG_EOR, 0, 2, 0, 1, 0, 0));
        break;
    }
    if (incdec) {
        j_lazy_on(j);
        j_lazy_a(j, 0, 1);
        j_lazy_res(j, incdec == 1 ? LF_INC : LF_DEC, 4, 2);
        j->fk = incdec == 1 ? FK_INC : FK_DEC;
    } else if (kind == 0 || kind == 8) {
        j_lazy(j, LF_ADD, 4, 2, 0);
        j->fk = FK_ADD;
    } else if (kind == 5) {
        j_lazy(j, LF_SUB, 4, 2, 0);
        j->fk = FK_SUB;
    } else {
        j_lazy(j, LF_LOGIC, 4, 2, 0);
        j->fk = FK_LOGIC;
    }
    if (kind == 8) jw(j, a_mov(0, JG(in->reg), 0));
    j->fsz = 4;
    j_cold_resume(j, k);
    return 1;
}
