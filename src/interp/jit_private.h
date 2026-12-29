/* Stack slots that only their own thread can reach. The first time a function's entry is translated its code is read
   once, along every branch, for places where the address of a stack slot is taken. A slot whose address nobody has is
   one that no other thread can reach, so nobody can tell in which order it is read and written, and its accesses are
   plain. On an M1 an ordered load of what an ordered store has just written is expensive, and compiled i386 code passes
   every argument and keeps most of its variables that way.

   Only functions that keep a frame pointer are read (push ebp; mov ebp, esp). Three groups of slots are told apart:
     locals     [ebp - n]: those below the lowest one whose address is taken, since objects extend upwards
     arguments  [ebp + 8 + n], which the caller wrote: all of them, if no address among them is taken
     outgoing   [esp + n]: those below every slot that the function reaches through ebp, or all if no address is taken
   An address computed with an index, or from esp, gives up its groups, but for two things that compilers do:
     a structure passed by value     lea edi, [esp + n]; ...; rep movs
       Only the copy uses the address, if every way on from there writes edi before anything reads it.
     a buffer of variable size       mov r, esp; sub r, size; ...; mov esp, r
       It lies below everything the function had until then, so its address reaches no local. But [esp] may be the
       buffer now. An outgoing slot is the thread's own only in space that a sub esp, n just before it has made, with no
       call and no place that is jumped to in between.
   What cannot be followed (a jump through a table that is not understood, ebp put to other use) gives up the function.
   Accesses with an index stay ordered, and so does code reached in another way, such as an exception's landing pad.

   An address into the middle of an object counts from there, not from the object's start. A program would have to give
   another thread only such an address, wait in the function for that thread to change a part below it, and use no lock
   or system call for that, to see its accesses out of order. */

enum { PV_SEEN = 1, PV_OWN = 2 };
enum { PV_CODE_MAX = 65536, PV_WORK_MAX = 4096, PV_SPANS = 64, PV_WALK_MAX = 1024 };

struct pv_function {
    uint32_t low, high;
};

static int jit_private = 1;
enum { PV_PAGE = 4096 / 4 };
static uint8_t **pv_pages; /* two bits for each byte of a code page, set at the starts of instructions */
static struct pv_function *pv_functions;
static size_t pv_count, pv_cap;
static pthread_mutex_t pv_lock = PTHREAD_MUTEX_INITIALIZER;

static int jwp_static(uint32_t start, uint32_t len);

static unsigned pv_at(uint32_t eip)
{
    uint8_t *page = pv_pages ? __atomic_load_n(&pv_pages[eip >> 12], __ATOMIC_ACQUIRE) : NULL;
    return page ? __atomic_load_n(&page[(eip & 4095) / 4], __ATOMIC_RELAXED) >> 2 * (eip & 3) & 3u : 0;
}

/* with pv_lock held */
static int pv_put(uint32_t eip, unsigned flags)
{
    uint8_t *page = pv_pages[eip >> 12];
    if (!page) {
        page = calloc(1, PV_PAGE);
        if (!page) return 0;
        __atomic_store_n(&pv_pages[eip >> 12], page, __ATOMIC_RELEASE);
    }
    uint8_t *at = &page[(eip & 4095) / 4];
    unsigned shift = 2 * (eip & 3);
    __atomic_store_n(at, (uint8_t)((*at & ~(3u << shift)) | flags << shift), __ATOMIC_RELAXED);
    return 1;
}

/* guest pages first to last hold other code from now on */
static void pv_drop(uint32_t first, uint32_t last)
{
    pthread_mutex_lock(&pv_lock);
    for (size_t k = 0; k < pv_count;) {
        struct pv_function *f = &pv_functions[k];
        if (f->high >> 12 < first || f->low >> 12 > last) {
            ++k;
            continue;
        }
        for (uint32_t at = f->low; at <= f->high; ++at)
            if (pv_pages[at >> 12]) pv_put(at, 0);
        *f = pv_functions[--pv_count];
    }
    pthread_mutex_unlock(&pv_lock);
}

static int pv_readable(uint32_t eip) { return eip < STUB_BASE && gmem_is_mapped(eip, 16) && jwp_static(eip, 16); }

static int pv_entry(uint32_t eip)
{
    if (!pv_readable(eip)) return 0;
    const uint8_t *p = g2code(eip);
    return p[0] == 0x55 && ((p[1] == 0x89 && p[2] == 0xe5) || (p[1] == 0x8b && p[2] == 0xec));
}

struct pv_scan {
    int locals, args, out;  /* not given up yet */
    int32_t taken;          /* the lowest local whose address is taken */
    int32_t lowest;         /* of the slots reached through ebp */
    int32_t esp;            /* where the prologue leaves it, from ebp */
    uint32_t low, high;
    unsigned nwork;
    unsigned nseen;
    uint32_t origin;
    int buffer;             /* it makes one of variable size */
    uint32_t buffer_end;    /* the mov esp, r of the one at hand */
    unsigned nspans;
    uint32_t marked[2];     /* the first and the last bit set in bitmap and target, which are empty again after a scan */
    struct {
        uint32_t from, to;
    } spans[PV_SPANS];      /* code that was taken to run from its start */
    uint32_t work[PV_WORK_MAX];
    uint8_t bitmap[2 * PV_CODE_MAX / 8]; /* around the entry */
    uint8_t target[2 * PV_CODE_MAX / 8]; /* what jumps go to */
    uint8_t walked[2 * PV_CODE_MAX / 8];
};

/* an instruction; since: the one that began to make the space above esp that it reads or writes, or 0 */
struct pv_code {
    uint32_t eip, since;
};

static void pv_mark(struct pv_scan *s, uint8_t *bits, uint32_t at)
{
    bits[at >> 3] |= (uint8_t)(1u << (at & 7));
    if (at < s->marked[0]) s->marked[0] = at;
    if (at > s->marked[1]) s->marked[1] = at;
}

static int pv_visit(struct pv_scan *s, uint32_t eip)
{
    uint32_t at = eip - s->origin;
    if (at >= 2 * PV_CODE_MAX) return -1;
    if (s->bitmap[at >> 3] >> (at & 7) & 1) return 0;
    pv_mark(s, s->bitmap, at);
    return 1;
}

/* Which of the fields reg (1) and rm (2) of an instruction with a ModRM byte name 32-bit registers, -1 if unknown. */
static int pv_registers(const struct insn *in)
{
    unsigned op = in->op;
    if (op < 0x40) return (op & 7) == 1 || (op & 7) == 3 ? 3 : (op & 7) < 4 ? 0 : -1;
    if (op >= 0xd8 && op <= 0xdf) return 0;
    if (op >= 0x140 && op <= 0x14f) return 3;
    if (op >= 0x200) return op >= 0x300 ? 2 : op == 0x2f0 || op == 0x2f1 ? 3 : 0;
    if (op >= 0x190 && op <= 0x19f) return 0;
    switch (op) {
    case 0x69: case 0x6b: case 0x85: case 0x87: case 0x89: case 0x8b:
    case 0x1a3: case 0x1a4: case 0x1a5: case 0x1ab: case 0x1ac: case 0x1ad: case 0x1af:
    case 0x1b1: case 0x1b3: case 0x1b7: case 0x1bb: case 0x1bc: case 0x1bd: case 0x1bf: case 0x1c1:
        return 3;
    case 0x81: case 0x83: case 0x8f: case 0xc1: case 0xc7: case 0xd1: case 0xd3: case 0xf7: case 0xff:
    case 0x1ba: case 0x12a: case 0x16e: case 0x17e: case 0x1c4:
        return 2;
    case 0x8d: case 0x1b6: case 0x1be: case 0x12c: case 0x12d: case 0x150: case 0x1c5: case 0x1d7:
        return 1;
    case 0x80: case 0x84: case 0x86: case 0x88: case 0x8a: case 0xc0: case 0xc6: case 0xd0: case 0xd2: case 0xf6: case 0xfe:
    case 0x10d: case 0x118: case 0x11f: case 0x1ae: case 0x1b0: case 0x1c0: case 0x1c7:
        return 0;
    default:
        break;
    }
    if ((op >= 0x110 && op <= 0x117) || (op >= 0x128 && op <= 0x12f) || (op >= 0x151 && op <= 0x17f) ||
        op == 0x1c2 || op == 0x1c6 || (op >= 0x1d0 && op <= 0x1fe)) return 0;
    return -1;
}

/* the addresses of a jump through a table in read-only code or data, jmp [r * 4 + table] */
static int pv_table(struct pv_scan *s, const struct insn *in)
{
    if (in->mod != 0 || in->base != 0xff || in->index == 0xff || in->scale != 2) return 0;
    uint32_t table = (uint32_t)in->disp;
    for (unsigned k = 0; k < 1024; ++k, table += 4) {
        if (!gmem_is_mapped(table, 4)) return k > 0;
        uint32_t to = mr32(table);
        if (to - s->origin >= 2 * PV_CODE_MAX || !pv_readable(to)) return k > 0;
        if (s->nwork == PV_WORK_MAX) return 0;
        s->work[s->nwork++] = to;
    }
    return 0;
}

enum { PV_GO, PV_STOP, PV_FAIL };
enum { PV_APART, PV_WRITES, PV_READS };

/* what an instruction does with register r (not esp or ebp): nothing, only write all of it, or anything else */
static int pv_uses(const struct insn *in, unsigned r)
{
    unsigned op = in->op;
    int whole = !(in->pfx & PFX_66);
    if (in->has_modrm) {
        int registers = pv_registers(in), memory = in->mod != 3;
        if (registers < 0 || (memory && (in->base == r || in->index == r))) return PV_READS;
        int reg = registers & 1 && in->reg == r, rm = registers & 2 && !memory && in->rm == r;
        if (!reg && !rm) return PV_APART;
        if (reg && rm) return whole && (op == 0x31 || op == 0x33) ? PV_WRITES : PV_READS;
        if (reg) return whole && (op == 0x8b || op == 0x8d || op == 0x1b6 || op == 0x1b7 || op == 0x1be || op == 0x1bf) ? PV_WRITES : PV_READS;
        return whole && (op == 0x89 || op == 0xc7) ? PV_WRITES : PV_READS;
    }
    if (op >= 0x40 && op <= 0x5f) return (op & 7) != r ? PV_APART : op >= 0x58 && whole ? PV_WRITES : PV_READS;
    if (op >= 0x91 && op <= 0x97) return (op & 7) == r || r == R_EAX ? PV_READS : PV_APART;
    if (op >= 0xb8 && op <= 0xbf) return (op & 7) != r ? PV_APART : whole ? PV_WRITES : PV_READS;
    if (op >= 0xb0 && op <= 0xb7) return (op & 3) == r ? PV_READS : PV_APART;
    if (op == 0x90 || op == 0x9b || op == 0xfc || op == 0x68 || op == 0x6a) return PV_APART;
    /* the rest has registers of its own: strings, eax, ecx and edx */
    if (r != R_EDI || (op >= 0xa4 && op <= 0xa7) || op == 0xaa || op == 0xab || op == 0xae || op == 0xaf || op == 0x60) return PV_READS;
    return PV_APART;
}

static int pv_jumps(unsigned op)
{
    return (op >= 0x70 && op <= 0x7f) || (op >= 0x180 && op <= 0x18f) || (op >= 0xe0 && op <= 0xe3) || op == 0xeb || op == 0xe9;
}

/* whether an instruction neither leaves the straight line nor touches esp */
static int pv_straight(const struct insn *in)
{
    unsigned op = in->op;
    if (!in->has_modrm) return (op >= 0xb0 && op <= 0xbf) || op == 0x90 || op == 0xfc || (op >= 0x40 && op <= 0x4f && op != 0x44 && op != 0x4c);
    int registers = pv_registers(in);
    if (registers < 0 || op == 0xff || op == 0x8f) return 0;
    return !(registers & 1 && in->reg == R_ESP) && !(registers & 2 && in->mod == 3 && in->rm == R_ESP);
}

static int pv_span(struct pv_scan *s, uint32_t from, uint32_t to)
{
    if (s->nspans == PV_SPANS) return 0;
    s->spans[s->nspans].from = from;
    s->spans[s->nspans++].to = to;
    return 1;
}

/* whether a jump goes into the code after from, up to the instruction at to */
static int pv_entered(const struct pv_scan *s, uint32_t from, uint32_t to)
{
    for (uint32_t at = from + 1 - s->origin; at <= to - s->origin; ++at)
        if (at >= 2 * PV_CODE_MAX || s->target[at >> 3] >> (at & 7) & 1) return 1;
    return 0;
}

/* whether every way on from eip writes edi before anything reads it */
static int pv_edi_dead(struct pv_scan *s, uint32_t eip)
{
    uint32_t work[64];
    unsigned nwork = 0, count = 0;
    memset(s->walked, 0, sizeof(s->walked));
    work[nwork++] = eip;
    while (nwork) {
        eip = work[--nwork];
        for (;;) {
            struct insn in;
            uint32_t at = eip - s->origin;
            if (at >= 2 * PV_CODE_MAX || ++count > PV_WALK_MAX) return 0;
            if (s->walked[at >> 3] >> (at & 7) & 1 || pv_entry(eip)) break;
            s->walked[at >> 3] |= (uint8_t)(1u << (at & 7));
            if (!pv_readable(eip) || interp_decode(eip, &in) <= 0) return 0;
            if (in.op == 0xcc || in.op == 0xf4 || in.op == 0x10b) break;
            if (pv_jumps(in.op)) {
                int32_t by = in.imm_size == 1 ? (int8_t)in.imm : (int32_t)in.imm;
                if (in.imm_size == 2 || nwork == 64) return 0;
                work[nwork++] = in.next + (uint32_t)by;
                if (in.op == 0xeb || in.op == 0xe9) break;
            } else if (in.op != 0xe8) {
                int uses = pv_uses(&in, R_EDI);
                if (uses == PV_WRITES) break;
                if (uses == PV_READS || in.op == 0xc2 || in.op == 0xc3 || (in.op == 0xff && (in.reg == 4 || in.reg == 5))) return 0;
            }
            eip = in.next;
        }
    }
    return 1;
}

/* the lea edi, [esp + n] at eip: whether it is for a copy alone */
static int pv_copy(struct pv_scan *s, uint32_t eip, const struct insn *lea)
{
    uint32_t at = lea->next;
    if (lea->reg != R_EDI || lea->index != 0xff || lea->pfx) return 0;
    for (unsigned k = 0; k < 16; ++k) {
        struct insn in;
        if (!pv_readable(at) || interp_decode(at, &in) <= 0) return 0;
        if ((in.op == 0xa4 || in.op == 0xa5) && in.pfx & PFX_F3 && !(in.pfx & PFX_67)) return pv_edi_dead(s, in.next) && pv_span(s, eip, at);
        if (!pv_straight(&in) || pv_uses(&in, R_EDI) != PV_APART) return 0;
        at = in.next;
    }
    return 0;
}

/* the mov r, esp before next: whether it begins a buffer of variable size */
static int pv_buffer(struct pv_scan *s, uint32_t eip, uint32_t next, unsigned r)
{
    int less = 0;
    for (unsigned k = 0; k < 16; ++k) {
        struct insn in;
        if (!pv_readable(next) || interp_decode(next, &in) <= 0) return 0;
        unsigned op = in.op;
        int into = op == 0x29 || op == 0x89 || op == 0x81 || op == 0x83, from = op == 0x2b || op == 0x8b;
        if (less && !in.pfx && in.mod == 3 && ((op == 0x89 && in.rm == R_ESP && in.reg == r) || (op == 0x8b && in.reg == R_ESP && in.rm == r))) {
            s->buffer = 1;
            s->buffer_end = next;
            return pv_span(s, eip, next);
        }
        if (!pv_straight(&in)) return 0;
        int uses = pv_uses(&in, r);
        if (uses != PV_APART) {
            int sub = !in.pfx && ((into && op != 0x89 && in.mod == 3 && in.rm == r && (op == 0x29 ? in.reg != r : in.reg == 5)) ||
                                  (from && op == 0x2b && in.reg == r && !(in.mod == 3 && in.rm == r) && in.base != r && in.index != r));
            int kept = op == 0x89 && in.reg == r && in.mod != 3 && in.base != r && in.index != r;
            if (sub && !less) less = 1;
            else if (!kept || !less) return 0;
        }
        next = in.next;
    }
    return 0;
}

static int pv_step(struct pv_scan *s, uint32_t eip, const struct insn *in)
{
    unsigned op = in->op;
    if (in->has_modrm) {
        int memory = in->mod != 3, lea = op == 0x8d, registers = pv_registers(in);
        if (registers < 0) return PV_FAIL;
        if (memory && in->index == R_EBP) {
            if (lea) s->locals = s->args = s->out = 0;
        } else if (memory && in->base == R_EBP) {
            int up = lea && in->reg != R_ESP;
            if (up && in->index != 0xff) s->locals = s->args = s->out = 0;
            else if (up && in->disp < 0) s->taken = in->disp < s->taken ? in->disp : s->taken;
            else if (up) s->args = 0;
            if (in->disp < s->lowest) s->lowest = in->disp;
        } else if (memory && in->base == R_ESP) {
            if (lea && in->reg != R_ESP && !pv_copy(s, eip, in)) s->locals = s->out = 0;
            if (lea && in->index != 0xff) s->out = 0;
        }
        int reg = registers & 1 && (in->reg == R_ESP || in->reg == R_EBP);
        int rm = registers & 2 && !memory && (in->rm == R_ESP || in->rm == R_EBP);
        if (lea && in->reg == R_EBP) return PV_FAIL;
        if (!lea && (reg || rm)) {
            if ((op == 0x81 || op == 0x83) && in->rm == R_ESP) {
                if (in->reg == 4) s->locals = s->out = 0;       /* and: locals are reached through esp then */
                else if (in->reg != 0 && in->reg != 5) return PV_FAIL;
            } else if ((op == 0x89 && !memory && in->rm == R_ESP && in->reg == R_EBP) ||
                       (op == 0x8b && !memory && in->reg == R_ESP && in->rm == R_EBP)) {
                /* mov esp, ebp */
            } else if (eip == s->buffer_end) {
                /* the buffer is there */
            } else if ((op == 0x89 && in->reg == R_ESP && (memory || in->rm != R_EBP)) || (op == 0x8b && !memory && in->rm == R_ESP && in->reg != R_EBP)) {
                if (memory || in->pfx || !pv_buffer(s, eip, in->next, op == 0x89 ? in->rm : in->reg)) s->locals = s->out = 0;
            } else if (((op == 0x29 || op == 0x89) && !memory && in->rm == R_ESP) || ((op == 0x2b || op == 0x8b) && in->reg == R_ESP)) {
                s->locals = s->out = 0;                         /* alloca and its end */
            } else {
                return PV_FAIL;
            }
        }
        if (op == 0xff && in->reg == 4) return pv_table(s, in) ? PV_STOP : PV_FAIL;
        if (op == 0xff && in->reg == 5) return PV_FAIL;
        return PV_GO;
    }
    if (pv_jumps(op)) {
        int32_t by = in->imm_size == 1 ? (int8_t)in->imm : in->imm_size == 4 ? (int32_t)in->imm : 0;
        if (!by && in->imm_size == 2) return PV_FAIL;
        if (s->nwork == PV_WORK_MAX) return PV_FAIL;
        s->work[s->nwork++] = in->next + (uint32_t)by;
        return op == 0xeb || op == 0xe9 ? PV_STOP : PV_GO;
    }
    if (op < 0x40) return (op & 7) == 4 || (op & 7) == 5 ? PV_GO : PV_FAIL;
    if (op >= 0x40 && op <= 0x5f) {
        unsigned r = op & 7;
        if (op == 0x5d) return PV_STOP;                         /* the caller's frame from here on */
        if (r == R_EBP) return PV_FAIL;
        if (r == R_ESP) s->locals = s->out = 0;
        return op == 0x5c || op == 0x44 || op == 0x4c ? PV_FAIL : PV_GO;
    }
    if ((op >= 0x91 && op <= 0x97) || (op >= 0xb8 && op <= 0xbf) || (op >= 0x1c8 && op <= 0x1cf))
        return (op & 7) == R_ESP || (op & 7) == R_EBP ? PV_FAIL : PV_GO;
    if ((op >= 0xa0 && op <= 0xaf) || (op >= 0xb0 && op <= 0xb7)) return PV_GO;
    switch (op) {
    case 0xc2: case 0xc3: case 0xc9: case 0xcc: case 0xf4: case 0x10b:
        return PV_STOP;
    case 0x68: case 0x6a: case 0x90: case 0x98: case 0x99: case 0x9b: case 0x9c: case 0x9d: case 0x9e: case 0x9f: case 0xe8:
    case 0xf5: case 0xf8: case 0xf9: case 0xfc: case 0xfd: case 0x131: case 0x177: case 0x1a2:
        return PV_GO;
    default:
        return PV_FAIL;
    }
}

static void pv_prologue(struct pv_scan *s, uint32_t eip)
{
    for (unsigned k = 0; k < 16 && pv_readable(eip); ++k) {
        struct insn in;
        if (interp_decode(eip, &in) <= 0) return;
        if ((in.op >= 0x50 && in.op <= 0x57) || (in.op == 0xe8 && !in.imm)) s->esp -= 4;
        else if (in.op >= 0x58 && in.op <= 0x5f) s->esp += 4;     /* call; pop: the address of the code */
        else if ((in.op == 0x81 || in.op == 0x83) && in.mod == 3 && in.rm == R_ESP) {
            if (in.reg == 5) s->esp -= in.op == 0x83 ? (int8_t)in.imm : (int32_t)in.imm;
            return;
        } else if (in.op != 0x89 && in.op != 0x8b && in.op != 0x8d) return;
        eip = in.next;
    }
}

/* how much space the instruction leaves above esp that was made just before, *since being where that began */
static int32_t pv_room(const struct insn *in, uint32_t eip, int32_t room, uint32_t *since)
{
    unsigned op = in->op;
    int32_t more = 0;
    if ((op == 0x81 || op == 0x83) && in->mod == 3 && in->rm == R_ESP && (in->reg == 0 || in->reg == 5)) {
        more = op == 0x83 ? (int8_t)in->imm : (int32_t)in->imm;
        if (more < 0 || more > PV_CODE_MAX || in->pfx) return 0;
        if (in->reg == 0) more = -more;
    } else if ((op >= 0x50 && op <= 0x57) || op == 0x68 || op == 0x6a || (op == 0xff && in->reg == 6)) {
        if (in->pfx & PFX_66) return 0;
        more = 4;
    } else if (!pv_straight(in) && !pv_jumps(op)) {
        return 0;
    }
    if (more > 0 && !room) *since = eip;
    return room + more > 0 && room + more <= PV_CODE_MAX ? room + more : 0;
}

/* the most bytes at its operand that the instruction reads or writes */
static int32_t pv_size(const struct insn *in)
{
    return in->op < 0xd8 || (in->op >= 0xf0 && in->op < 0x110) || (in->op >= 0x140 && in->op < 0x150) || (in->op >= 0x190 && in->op < 0x1c2) ? 4 : 16;
}

/* whether the instruction, which may be in space made since the one at since (0: none), reads or writes a stack slot of
   its own */
static int pv_private(const struct pv_scan *s, const struct insn *in, uint32_t eip, uint32_t since)
{
    if (!in->has_modrm || in->mod == 3 || in->index != 0xff || in->op == 0x8d) return 0;
    int32_t size = pv_size(in);
    if (in->base == R_EBP && in->disp >= 8) return s->args;
    if (in->base == R_EBP) return s->locals && in->disp < 0 && (!s->taken || in->disp + size <= s->taken);
    if (in->base != R_ESP || !s->out || in->disp < 0) return 0;
    if (s->buffer) return since && !pv_entered(s, since, eip);
    /* a callee that pops 4 bytes itself leaves esp higher until the caller takes them back */
    return (s->locals && !s->taken) || in->disp + size + 4 <= s->lowest - s->esp;
}

/* reads the function that starts at entry, once */
static void pv_function(uint32_t entry)
{
    if (!jit_private || !jit_order || pv_at(entry) || !pv_entry(entry)) return;
    pthread_mutex_lock(&pv_lock);
    if (!pv_pages) {
        void *table = mmap(NULL, sizeof(*pv_pages) << 20, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, S32_VM(S32_VM_TRANSLATOR_TABLES), 0);
        if (table != MAP_FAILED) __atomic_store_n(&pv_pages, table, __ATOMIC_RELEASE);
    }
    static struct pv_scan *s;
    static struct pv_code *seen;
    if (!s) s = calloc(1, sizeof(*s));
    if (!seen) seen = malloc(PV_CODE_MAX * sizeof(*seen));
    if (!pv_pages || !s || !seen || pv_at(entry)) goto out;
    memset(s, 0, offsetof(struct pv_scan, spans));
    s->marked[0] = UINT32_MAX;
    s->locals = s->args = s->out = 1;
    s->low = s->high = entry;
    s->origin = entry - PV_CODE_MAX;
    pv_prologue(s, entry + 3);
    int state = PV_GO;
    /* the push and the mov of the prologue are left out, since they are what makes the frame */
    seen[s->nseen++] = (struct pv_code){entry, 0};
    pv_visit(s, entry);
    s->work[s->nwork++] = entry + 3;
    while (s->nwork && state != PV_FAIL) {
        uint32_t eip = s->work[--s->nwork], since = 0;
        int32_t room = 0;
        for (state = PV_GO; state == PV_GO;) {
            struct insn in;
            int first = pv_visit(s, eip);
            if (!first || pv_entry(eip)) break;                 /* the next function, after a call that does not return */
            if (first < 0 || s->nseen == PV_CODE_MAX || !pv_readable(eip) || interp_decode(eip, &in) <= 0) {
                state = PV_FAIL;
                break;
            }
            int made = in.has_modrm && in.mod != 3 && in.base == R_ESP && in.disp >= 0 && in.disp + pv_size(&in) <= room;
            seen[s->nseen++] = (struct pv_code){eip, made ? since : 0};
            room = pv_room(&in, eip, room, &since);
            if (eip < s->low) s->low = eip;
            if (eip > s->high) s->high = eip;
            unsigned before = s->nwork;
            state = pv_step(s, eip, &in);
            for (unsigned k = before; k < s->nwork; ++k) {
                uint32_t at = s->work[k] - s->origin;
                if (at < 2 * PV_CODE_MAX) pv_mark(s, s->target, at);
            }
            eip = in.next;
        }
    }
    if (pv_count == pv_cap) {
        size_t cap = pv_cap ? 2 * pv_cap : 1024;
        struct pv_function *more = realloc(pv_functions, cap * sizeof(*more));
        if (!more) goto done;
        pv_functions = more;
        pv_cap = cap;
    }
    pv_functions[pv_count++] = (struct pv_function){s->low, s->high};
    for (unsigned k = 0; k < s->nspans; ++k)
        if (pv_entered(s, s->spans[k].from, s->spans[k].to)) s->locals = s->out = 0;
    if (state == PV_FAIL) s->nseen = 1;
    for (unsigned k = 0; k < s->nseen; ++k) {
        struct insn in;
        uint32_t eip = seen[k].eip;
        unsigned flags = PV_SEEN | (state != PV_FAIL && interp_decode(eip, &in) > 0 && pv_private(s, &in, eip, seen[k].since) ? PV_OWN : 0), have = pv_at(eip);
        pv_put(eip, have ? flags & have : flags);
    }
done:
    if (s->marked[0] <= s->marked[1]) {
        uint32_t from = s->marked[0] >> 3, bytes = (s->marked[1] >> 3) - from + 1;
        memset(s->bitmap + from, 0, bytes);
        memset(s->target + from, 0, bytes);
    }
out:
    pthread_mutex_unlock(&pv_lock);
}

/* whether only this thread can reach the stack slot [base + disp] of the instruction at eip */
static int pv_own(uint32_t eip, unsigned base, int32_t disp)
{
    struct insn in;
    return pv_at(eip) & PV_OWN && interp_decode(eip, &in) > 0 && in.base == base && in.disp == disp;
}
