#include "call.h"
#include "load.h"

#include <mach/mach.h>
#include <pthread.h>
#include <signal.h>
#include <string.h>
#include <unistd.h>

extern mach_port_t mach_reply_port(void);

/* The registers of a thread and the exceptions of Mach as an Intel program knows them. The translator needs the faults of
   its pages for itself, so macOS never learns of the ports that the program sets. */

enum { S_REGISTERS64 = 4, S_FLOATS64, S_CAUSE64, S_REGISTERS, S_FLOATS, S_CAUSE };
enum { STATE_WORDS = 1296 };

struct registers {
    uint64_t rax, rbx, rcx, rdx, rdi, rsi, rbp, rsp, r8, r9, r10, r11, r12, r13, r14, r15, rip, rflags, cs, fs, gs;
};

struct floats {
    uint32_t reserved[2];
    uint16_t control, status;
    uint8_t tag, none;
    uint16_t opcode;
    uint32_t place[4], mxcsr, mxcsr_mask;
    uint8_t st[8][16];
    x64_xmm x[16];
    uint8_t rest[96 + 4];
} __attribute__((packed));

struct cause {
    uint16_t trap, cpu;
    uint32_t error;
    uint64_t address;
};

static const uint8_t order[] = {X_RAX, X_RBX, X_RCX, X_RDX, X_RDI, X_RSI, X_RBP, X_RSP, X_R8, X_R9, X_R10, X_R11, X_R12, X_R13, X_R14, X_R15};
static struct x64_port of_task[EXC_TYPES_COUNT];
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;

static uint64_t argument(const struct x64_cpu *c, unsigned n)
{
    static const uint8_t from[] = {X_RDI, X_RSI, X_RDX, X_RCX, X_R8, X_R9};
    return n < 6 ? c->r[from[n]] : ((const uint64_t *)c->r[X_RSP])[n - 5];
}

static int give(struct x64_cpu *c, kern_return_t result)
{
    c->r[X_RAX] = (uint32_t)result;
    return 0;
}

/* Registers */

static size_t size_of(int flavor)
{
    static const size_t sizes[] = {sizeof(struct registers), sizeof(struct floats), sizeof(struct cause)};
    return flavor >= S_REGISTERS64 && flavor <= S_CAUSE64 ? sizes[flavor - S_REGISTERS64] : 0;
}

/* S_REGISTERS and the two after it have a head that names what follows */
static int unwrap(int *flavor, uint32_t **state, uint32_t *count, int new)
{
    if (*flavor >= S_REGISTERS && *flavor <= S_CAUSE) {
        int inner = *flavor - S_REGISTERS + S_REGISTERS64;
        if (*count < 2 + size_of(inner) / 4 || (!new && (*state)[0] != (uint32_t)inner)) return 0;
        (*state)[0] = (uint32_t)inner;
        (*state)[1] = (uint32_t)size_of(inner) / 4;
        *flavor = inner;
        *state += 2;
        *count -= 2;
    }
    return size_of(*flavor) && *count >= size_of(*flavor) / 4;
}

static void show(const struct x64_thread *t, int flavor, void *state)
{
    const struct x64_cpu *c = &t->cpu;
    if (flavor == S_REGISTERS64) {
        struct registers r = {.rip = c->rip, .rflags = c->flags, .cs = 0x2b};
        for (unsigned k = 0; k < 16; ++k) (&r.rax)[k] = c->r[order[k]];
        memcpy(state, &r, sizeof(r));
    } else if (flavor == S_FLOATS64) {
        struct floats f = {.control = 0x37f, .mxcsr = c->mxcsr, .mxcsr_mask = 0xffff};
        memcpy(f.x, c->x, sizeof(f.x));
        memcpy(state, &f, sizeof(f));
    } else {
        memcpy(state, &(struct cause){.trap = t->trap, .error = t->trap_error, .address = t->trap_address}, sizeof(struct cause));
    }
}

static void change(struct x64_thread *t, int flavor, const void *state)
{
    struct x64_cpu *c = &t->cpu;
    if (flavor == S_REGISTERS64) {
        struct registers r;
        memcpy(&r, state, sizeof(r));
        for (unsigned k = 0; k < 16; ++k) c->r[order[k]] = (&r.rax)[k];
        c->rip = r.rip;
        c->flags = r.rflags;
    } else if (flavor == S_FLOATS64) {
        struct floats f;
        memcpy(&f, state, sizeof(f));
        memcpy(c->x, f.x, sizeof(f.x));
        c->mxcsr = f.mxcsr;
    }
}

/* What a thread has that does not run the program's code */
static int show_native(thread_act_t thread, int flavor, void *state)
{
    arm_thread_state64_t s;
    mach_msg_type_number_t count = ARM_THREAD_STATE64_COUNT;
    kern_return_t result = thread_get_state(thread, ARM_THREAD_STATE64, (thread_state_t)&s, &count);
    if (result) return result;
    struct x64_thread t = {.cpu = {.rip = arm_thread_state64_get_pc(s), .flags = 0x202, .mxcsr = 0x1f80}};
    t.cpu.r[X_RSP] = arm_thread_state64_get_sp(s);
    t.cpu.r[X_RBP] = arm_thread_state64_get_fp(s);
    show(&t, flavor, state);
    return KERN_SUCCESS;
}

int x64_get_state(struct x64_cpu *c)
{
    int flavor = (int)argument(c, 1);
    uint32_t *state = (uint32_t *)argument(c, 2), *count = (uint32_t *)argument(c, 3), room = *count;
    uint32_t head = flavor >= S_REGISTERS ? 2 : 0;
    if (!unwrap(&flavor, &state, &room, 1)) return give(c, KERN_INVALID_ARGUMENT);
    kern_return_t result = KERN_SUCCESS;
    struct x64_thread *t = x64_thread_of((thread_act_t)argument(c, 0));
    if (t) show(t, flavor, state);
    else result = show_native((thread_act_t)argument(c, 0), flavor, state);
    if (!result) *count = head + (uint32_t)size_of(flavor) / 4;
    return give(c, result);
}

int x64_set_state(struct x64_cpu *c)
{
    int flavor = (int)argument(c, 1);
    uint32_t *state = (uint32_t *)argument(c, 2), count = (uint32_t)argument(c, 3);
    struct x64_thread *t = x64_thread_of((thread_act_t)argument(c, 0));
    if (!unwrap(&flavor, &state, &count, 0)) return give(c, KERN_INVALID_ARGUMENT);
    if (!t || !t->parked) return give(c, KERN_FAILURE);
    change(t, flavor, state);
    return give(c, KERN_SUCCESS);
}

/* A thread stops between two instructions of the program or in a function of the system: all its registers are in cpu then. */
int x64_suspend(struct x64_cpu *c)
{
    thread_act_t thread = (thread_act_t)argument(c, 0);
    struct x64_thread *t = x64_thread_of(thread);
    if (!t || t == X64_THREAD(c)) {
        X64_THREAD(c)->in_system = 1;
        kern_return_t result = thread_suspend(thread);
        X64_THREAD(c)->in_system = 0;
        return give(c, result);
    }
    __atomic_add_fetch(&t->park, 1, __ATOMIC_SEQ_CST);
    kern_return_t result;
    for (unsigned k = 0; !(result = thread_suspend(thread)); ++k) {
        if (t->in_system || t->parked || !x64_inside(&t->cpu) || k > 20000) break;
        t->cpu.wanted = 1;
        thread_resume(thread);
        usleep(k < 100 ? 10 : 100);
    }
    __atomic_sub_fetch(&t->park, 1, __ATOMIC_SEQ_CST);
    return give(c, result);
}

void x64_park(struct x64_thread *t)
{
    while (__atomic_load_n(&t->park, __ATOMIC_SEQ_CST)) {
        t->parked = 1;
        usleep(10);
    }
    t->parked = 0;
}

/* Ports for exceptions */

static struct x64_port *ports_of(mach_port_t whose)
{
    struct x64_thread *t = whose == mach_task_self() ? NULL : x64_thread_of(whose);
    return t ? t->ports : of_task;
}

static void set_ports(struct x64_port *ports, uint64_t mask, struct x64_port new)
{
    pthread_mutex_lock(&lock);
    for (unsigned k = 1; k < EXC_TYPES_COUNT; ++k) {
        if (!(mask >> k & 1)) continue;
        if (new.port) mach_port_mod_refs(mach_task_self(), new.port, MACH_PORT_RIGHT_SEND, 1);
        if (ports[k].port) mach_port_deallocate(mach_task_self(), ports[k].port);
        ports[k] = new;
    }
    pthread_mutex_unlock(&lock);
}

static void get_ports(struct x64_port *ports, uint64_t mask, exception_mask_t *masks, mach_msg_type_number_t *count, mach_port_t *port, exception_behavior_t *behavior,
                      thread_state_flavor_t *flavor)
{
    unsigned found = 0;
    pthread_mutex_lock(&lock);
    for (unsigned k = 1; k < EXC_TYPES_COUNT; ++k) {
        if (!(mask >> k & 1)) continue;
        unsigned n = 0;
        while (n < found && (port[n] != ports[k].port || behavior[n] != ports[k].behavior || flavor[n] != ports[k].flavor)) ++n;
        if (n == found) {
            if (found == *count) break;
            masks[found++] = 0;
            port[n] = ports[k].port;
            behavior[n] = ports[k].behavior;
            flavor[n] = ports[k].flavor;
            if (port[n]) mach_port_mod_refs(mach_task_self(), port[n], MACH_PORT_RIGHT_SEND, 1);
        }
        masks[n] |= 1u << k;
    }
    pthread_mutex_unlock(&lock);
    *count = found;
}

int x64_set_ports(struct x64_cpu *c)
{
    set_ports(ports_of((mach_port_t)argument(c, 0)), argument(c, 1), (struct x64_port){(mach_port_t)argument(c, 2), (exception_behavior_t)argument(c, 3), (int)argument(c, 4)});
    return give(c, KERN_SUCCESS);
}

int x64_get_ports(struct x64_cpu *c)
{
    get_ports(ports_of((mach_port_t)argument(c, 0)), argument(c, 1), (void *)argument(c, 2), (void *)argument(c, 3), (void *)argument(c, 4), (void *)argument(c, 5),
              (void *)argument(c, 6));
    return give(c, KERN_SUCCESS);
}

int x64_swap_ports(struct x64_cpu *c)
{
    struct x64_port *ports = ports_of((mach_port_t)argument(c, 0));
    get_ports(ports, argument(c, 1), (void *)argument(c, 5), (void *)argument(c, 6), (void *)argument(c, 7), (void *)argument(c, 8), (void *)argument(c, 9));
    set_ports(ports, argument(c, 1), (struct x64_port){(mach_port_t)argument(c, 2), (exception_behavior_t)argument(c, 3), (int)argument(c, 4)});
    return give(c, KERN_SUCCESS);
}

/* exception_raise and its five relatives of exc.defs and mach_exc.defs in one */
static int ask(struct x64_thread *t, struct x64_port to, int type, const int64_t code[2])
{
    struct {
        mach_msg_header_t head;
        uint32_t w[STATE_WORDS + 64];
    } m = {.head = {.msgh_remote_port = to.port, .msgh_local_port = mach_reply_port()}};
    int wide = (to.behavior & (int)MACH_EXCEPTION_CODES) != 0, kind = to.behavior & 0xff, flavor = to.flavor;
    uint32_t *w = m.w, count = STATE_WORDS, *state;
    mach_port_t thread = mach_thread_self();
    m.head.msgh_id = 2400 + kind + 4 * wide;
    m.head.msgh_bits = MACH_MSGH_BITS(MACH_MSG_TYPE_COPY_SEND, MACH_MSG_TYPE_MAKE_SEND_ONCE);
    if (kind != EXCEPTION_STATE) {
        mach_msg_port_descriptor_t ports[] = {{.name = thread, .disposition = MACH_MSG_TYPE_COPY_SEND, .type = MACH_MSG_PORT_DESCRIPTOR},
                                              {.name = mach_task_self(), .disposition = MACH_MSG_TYPE_COPY_SEND, .type = MACH_MSG_PORT_DESCRIPTOR}};
        m.head.msgh_bits |= MACH_MSGH_BITS_COMPLEX;
        *w++ = 2;
        memcpy(w, ports, sizeof(ports));
        w += sizeof(ports) / 4;
    }
    memcpy(w, &NDR_record, sizeof(NDR_record));
    w += sizeof(NDR_record) / 4;
    *w++ = (uint32_t)type;
    *w++ = 2;
    for (unsigned k = 0; k < 2; ++k) {
        *w++ = (uint32_t)code[k];
        if (wide) *w++ = (uint32_t)(code[k] >> 32);
    }
    if (kind != EXCEPTION_DEFAULT) {
        *w++ = (uint32_t)flavor;
        state = ++w;
        if (!unwrap(&flavor, &state, &count, 1)) return 0;
        show(t, flavor, state);
        w[-1] = (uint32_t)(state - w + size_of(flavor) / 4);
        w += w[-1];
    }
    m.head.msgh_size = (uint32_t)((uint8_t *)w - (uint8_t *)&m);
    mach_msg_return_t result = mach_msg(&m.head, MACH_SEND_MSG | MACH_RCV_MSG, m.head.msgh_size, sizeof(m), m.head.msgh_local_port, MACH_MSG_TIMEOUT_NONE, MACH_PORT_NULL);
    mach_port_mod_refs(mach_task_self(), m.head.msgh_local_port, MACH_PORT_RIGHT_RECEIVE, -1);
    mach_port_deallocate(mach_task_self(), thread);
    if (result || m.w[2]) return 0;
    if (kind != EXCEPTION_DEFAULT) {
        flavor = (int)m.w[3];
        count = m.w[4];
        state = &m.w[5];
        if (unwrap(&flavor, &state, &count, 0)) change(t, flavor, state);
    }
    return 1;
}

int x64_exception(struct x64_cpu *c, int number, int code, uint64_t address)
{
    static const struct {
        uint8_t type, trap;
    } kinds[32] = {[SIGSEGV] = {EXC_BAD_ACCESS, 14}, [SIGBUS] = {EXC_BAD_ACCESS, 14}, [SIGILL] = {EXC_BAD_INSTRUCTION, 6}, [SIGFPE] = {EXC_ARITHMETIC, 0}, [SIGTRAP] = {EXC_BREAKPOINT, 3}};
    struct x64_thread *t = X64_THREAD(c);
    int type = kinds[number].type, done = 0;
    int64_t codes[2] = {number == SIGBUS ? KERN_PROTECTION_FAILURE : 1, type == EXC_BAD_ACCESS ? (int64_t)address : 0};
    t->trap = kinds[number].trap;
    t->trap_address = address;
    if (!type) return 0;
    if (number == SIGTRAP) codes[0] = code == TRAP_BRKPT ? 2 : 1;
    struct x64_port to[] = {t->ports[type], of_task[type]};
    uint32_t parked = t->parked;
    t->parked = 1;
    for (unsigned k = 0; k < 2 && !done; ++k) done = to[k].port && ask(t, to[k], type, codes);
    t->parked = parked;
    return done;
}
