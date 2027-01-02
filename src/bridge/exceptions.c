/* Mach exceptions. The program's ports hear of the faults of its 32-bit code, from here: the system would tell them about
   the translator's. */
#include "bridge.h"
#include "../cpu/backend.h"
#include "../log.h"
#include "../fork_locks.h"

#include <mach/mach.h>
#include <pthread.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>

enum {
    TYPES = 14,
    VALID_MASK = (1 << TYPES) - 2,
    STATE_WORDS = 224,
    RAISE = 2401,
    WIDE_RAISE = 2405,
};

struct port {
    uint32_t name, behavior, flavor;
};

struct exception_ports {
    struct port of[TYPES];
};

static struct exception_ports task_ports;
static int used;
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;

static void hold(uint32_t name, int by)
{
    if (name && name != MACH_PORT_DEAD) mach_port_mod_refs(mach_task_self(), name, MACH_PORT_RIGHT_SEND, by);
}

struct request {
    uint32_t mask;
    const struct port *new;
    uint32_t *masks, *names, *behaviors, *flavors, *count;
    int thread;
};

static void answer(struct exception_ports *ports, const struct request *r)
{
    uint32_t n = 0;
    for (int type = 1; type < TYPES && r->masks; ++type) {
        if (!(r->mask & 1u << type)) continue;
        const struct port *p = &ports->of[type];
        uint32_t k = 0;
        while (k < n && (r->names[k] != p->name || r->behaviors[k] != p->behavior || r->flavors[k] != p->flavor)) ++k;
        if (k == n) {
            hold(p->name, 1);
            r->masks[n] = 0;
            r->names[n] = p->name;
            r->behaviors[n] = p->behavior;
            r->flavors[n++] = p->flavor;
        }
        r->masks[k] |= 1u << type;
    }
    if (r->count) *r->count = n;
    for (int type = 1; type < TYPES && r->new; ++type) {
        if (!(r->mask & 1u << type)) continue;
        hold(r->new->name, 1);
        hold(ports->of[type].name, -1);
        ports->of[type] = *r->new;
    }
}

static void answer_for_thread(struct gthread *t, void *context)
{
    const struct request *r = context;
    if (!t->exception_ports && !r->new) {
        if (r->count) *r->count = 0;
        return;
    }
    if (!t->exception_ports) t->exception_ports = calloc(1, sizeof(struct exception_ports));
    answer(t->exception_ports, r);
}

static kern_return_t exchange(uint32_t mask, const struct port *new, struct request *r)
{
    if (mask & ~(uint32_t)VALID_MASK) return KERN_INVALID_ARGUMENT;
    uint32_t behavior = new ? new->behavior & ~(uint32_t)MACH_EXCEPTION_CODES : 0;
    if (new && new->name && (behavior < EXCEPTION_DEFAULT || behavior > EXCEPTION_STATE_IDENTITY)) return KERN_INVALID_ARGUMENT;
    r->mask = mask;
    r->new = new;
    if (new && new->name) {
        __atomic_store_n(&used, 1, __ATOMIC_RELEASE);
        s32_signals_expect_faults((mask & EXC_MASK_BAD_ACCESS) != 0);
    }
    return KERN_SUCCESS;
}

static kern_return_t for_thread(uint32_t thread, uint32_t mask, const struct port *new, struct request *r)
{
    kern_return_t error = exchange(mask, new, r);
    if (error) return error;
    s32_lock(&lock);
    int found = s32_signals_with_port(thread, answer_for_thread, r);
    s32_unlock(&lock);
    return found ? KERN_SUCCESS : KERN_INVALID_ARGUMENT;
}

static kern_return_t for_task(uint32_t mask, const struct port *new, struct request *r)
{
    kern_return_t error = exchange(mask, new, r);
    if (error) return error;
    s32_lock(&lock);
    answer(&task_ports, r);
    s32_unlock(&lock);
    return KERN_SUCCESS;
}

#define PORT(c, at) &(struct port){A(c, at), A(c, (at) + 1), A(c, (at) + 2)}

BRIDGE(b_thread_get_exception_ports)
{
    struct request r = {.masks = AP(c, 2), .count = AP(c, 3), .names = AP(c, 4), .behaviors = AP(c, 5), .flavors = AP(c, 6)};
    R32(c, (uint32_t)for_thread(A(c, 0), A(c, 1), NULL, &r));
}

BRIDGE(b_thread_set_exception_ports)
{
    struct request r = {0};
    R32(c, (uint32_t)for_thread(A(c, 0), A(c, 1), PORT(c, 2), &r));
}

BRIDGE(b_thread_swap_exception_ports)
{
    struct request r = {.masks = AP(c, 5), .count = AP(c, 6), .names = AP(c, 7), .behaviors = AP(c, 8), .flavors = AP(c, 9)};
    R32(c, (uint32_t)for_thread(A(c, 0), A(c, 1), PORT(c, 2), &r));
}

BRIDGE(b_task_get_exception_ports)
{
    if (A(c, 0) != mach_task_self()) {
        R32(c, (uint32_t)task_get_exception_ports(A(c, 0), A(c, 1), AP(c, 2), AP(c, 3), AP(c, 4), AP(c, 5), AP(c, 6)));
        return;
    }
    struct request r = {.masks = AP(c, 2), .count = AP(c, 3), .names = AP(c, 4), .behaviors = AP(c, 5), .flavors = AP(c, 6)};
    R32(c, (uint32_t)for_task(A(c, 1), NULL, &r));
}

BRIDGE(b_task_set_exception_ports)
{
    if (A(c, 0) != mach_task_self()) {
        R32(c, (uint32_t)task_set_exception_ports(A(c, 0), A(c, 1), A(c, 2), (exception_behavior_t)A(c, 3),
                                                  (thread_state_flavor_t)A(c, 4)));
        return;
    }
    struct request r = {0};
    R32(c, (uint32_t)for_task(A(c, 1), PORT(c, 2), &r));
}

BRIDGE(b_task_swap_exception_ports)
{
    if (A(c, 0) != mach_task_self()) {
        R32(c, (uint32_t)task_swap_exception_ports(A(c, 0), A(c, 1), A(c, 2), (exception_behavior_t)A(c, 3),
                                                   (thread_state_flavor_t)A(c, 4), AP(c, 5), AP(c, 6), AP(c, 7), AP(c, 8),
                                                   AP(c, 9)));
        return;
    }
    struct request r = {.masks = AP(c, 5), .count = AP(c, 6), .names = AP(c, 7), .behaviors = AP(c, 8), .flavors = AP(c, 9)};
    R32(c, (uint32_t)for_task(A(c, 1), PORT(c, 2), &r));
}

static int kind_of(const struct cpu_fault *f, uint32_t codes[2])
{
    codes[1] = 0;
    switch (f->trapno) {
    case 14:
        codes[0] = f->sig == SIGBUS ? KERN_PROTECTION_FAILURE : KERN_INVALID_ADDRESS;
        codes[1] = f->vaddr;
        return EXC_BAD_ACCESS;
    case 13:
        codes[0] = 13;
        codes[1] = f->err;
        return EXC_BAD_ACCESS;
    case 0:
        codes[0] = 1;
        return EXC_ARITHMETIC;
    case 4:
        codes[0] = 2;
        return EXC_ARITHMETIC;
    case 5:
        codes[0] = 7;
        return EXC_SOFTWARE;
    case 16:
        codes[0] = 5;
        return EXC_ARITHMETIC;
    case 19:
        codes[0] = 8;
        return EXC_ARITHMETIC;
    case 1: case 3:
        codes[0] = f->trapno == 1 ? 1 : 2;
        return EXC_BREAKPOINT;
    case 6:
        codes[0] = 1;
        return EXC_BAD_INSTRUCTION;
    default:
        return 0;
    }
}

static uint32_t word_at(const uint32_t *message, uint32_t bytes) { return message[bytes / 4]; }

static int ask(struct gthread *t, const struct port *p, int type, const uint32_t codes[2], struct cpu_state *s)
{
    uint32_t message[(sizeof(mach_msg_header_t) + 64) / 4 + STATE_WORDS + 32] = {0}, n = sizeof(mach_msg_header_t) / 4;
    mach_msg_header_t *head = (mach_msg_header_t *)message;
    mach_port_t reply = MACH_PORT_NULL;
    if (mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE, &reply)) return 0;
    int wide = (p->behavior & MACH_EXCEPTION_CODES) != 0;
    uint32_t behavior = p->behavior & ~(uint32_t)MACH_EXCEPTION_CODES;
    if (behavior != EXCEPTION_STATE) {
        message[n++] = 2;
        const mach_port_t names[2] = {pthread_mach_thread_np((pthread_t)t->host_thread), mach_task_self()};
        for (int k = 0; k < 2; ++k, n += 3) {
            mach_msg_port_descriptor_t d = {.name = names[k], .disposition = MACH_MSG_TYPE_COPY_SEND, .type = MACH_MSG_PORT_DESCRIPTOR};
            memcpy(&message[n], &d, 12);
        }
    }
    memcpy(&message[n], &NDR_record, 8);
    n += 2;
    message[n++] = (uint32_t)type;
    message[n++] = 2;
    for (int k = 0; k < 2; ++k) {
        message[n++] = codes[k];
        if (wide) message[n++] = 0;
    }
    if (behavior != EXCEPTION_DEFAULT) {
        message[n] = p->flavor;
        uint32_t count = STATE_WORDS;
        if (s32_thread_state_of_fault(t, p->flavor, &message[n + 2], &count)) count = 0;
        message[n + 1] = count;
        n += 2 + count;
    }
    head->msgh_bits = MACH_MSGH_BITS(MACH_MSG_TYPE_COPY_SEND, MACH_MSG_TYPE_MAKE_SEND_ONCE) |
                      (behavior == EXCEPTION_STATE ? 0 : MACH_MSGH_BITS_COMPLEX);
    head->msgh_remote_port = p->name;
    head->msgh_local_port = reply;
    int id = head->msgh_id = (wide ? WIDE_RAISE : RAISE) + (int)behavior - EXCEPTION_DEFAULT;
    s32_debug("exceptions: %d, %x %x at %08x goes to port %x", type, codes[0], codes[1], s->eip, p->name);
    kern_return_t r = mach_msg(head, MACH_SEND_MSG | MACH_RCV_MSG, n * 4, sizeof(message), reply, MACH_MSG_TIMEOUT_NONE, MACH_PORT_NULL);
    mach_port_mod_refs(mach_task_self(), reply, MACH_PORT_RIGHT_RECEIVE, -1);
    const uint32_t code_at = sizeof(mach_msg_header_t) + 8;
    if (r || head->msgh_id != id + 100 || head->msgh_size < code_at + 4 || word_at(message, code_at) != KERN_SUCCESS) return 0;
    if (behavior != EXCEPTION_DEFAULT && head->msgh_size >= code_at + 12) {
        uint32_t flavor = word_at(message, code_at + 4), count = word_at(message, code_at + 8);
        if (count <= (head->msgh_size - code_at - 12) / 4) s32_set_state_of_fault(t, flavor, &message[code_at / 4 + 3], count);
    }
    return 1;
}

int s32_exception_raise(struct gthread *t, struct cpu_fault *f, struct cpu_state *s)
{
    uint32_t codes[2];
    int type;
    if (!__atomic_load_n(&used, __ATOMIC_ACQUIRE) || !(type = kind_of(f, codes))) return 0;
    if (getenv("S32_EXIT_BACKTRACE")) cpu_report_crash("exception", s->eip, s->regs, s->eflags, f->addr);
    struct port ports[2] = {{0}};
    s32_lock(&lock);
    if (t->exception_ports) ports[0] = t->exception_ports->of[type];
    ports[1] = task_ports.of[type];
    s32_unlock(&lock);
    if (!ports[0].name && !ports[1].name) return 0;
    int taken = 0;
    cpu_report_taken(type, s->eip, s->regs, s->eflags, f->vaddr);
    s32_signals_in_fault(t, f, s);
    for (int k = 0; k < 2 && !taken; ++k) taken = ports[k].name && ask(t, &ports[k], type, codes, s);
    s32_signals_in_fault(t, NULL, NULL);
    return taken;
}

void s32_exceptions_forget(struct gthread *t)
{
    struct exception_ports *ports = t->exception_ports;
    t->exception_ports = NULL;
    for (int type = 0; ports && type < TYPES; ++type) hold(ports->of[type].name, -1);
    free(ports);
}

/* the child of a fork has none of the ports */
void s32_exceptions_after_fork(struct gthread *self)
{
    pthread_mutex_init(&lock, NULL);
    memset(&task_ports, 0, sizeof(task_ports));
    if (self) self->exception_ports = NULL;
}

static const struct bridge_def defs[] = {
    BFN("_thread_get_exception_ports", b_thread_get_exception_ports),
    BFN("_thread_set_exception_ports", b_thread_set_exception_ports),
    BFN("_thread_swap_exception_ports", b_thread_swap_exception_ports),
    BFN("_task_get_exception_ports", b_task_get_exception_ports),
    BFN("_task_set_exception_ports", b_task_set_exception_ports),
    BFN("_task_swap_exception_ports", b_task_swap_exception_ports),
};

void bridge_exceptions_register(void)
{
    s32_fork_lock(&lock, 0);
    bridge_register(defs, sizeof(defs) / sizeof(defs[0]));
}
