#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Loads whose value makes the next load's address, and the ways out of such code that lead to a load that does not
   depend on it: Intel keeps them all in order. */

#define SLOTS 256

struct line { volatile uint32_t v; uint32_t pad[31]; };
struct node { struct node *volatile next; volatile uint32_t v; uint32_t pad[29]; };

static struct line data[SLOTS] __attribute__((aligned(128)));
static struct line flag[SLOTS] __attribute__((aligned(128)));
static struct node nodes[SLOTS] __attribute__((aligned(128)));
static struct line tail __attribute__((aligned(128)));
static struct line newest __attribute__((aligned(128)));
static struct node *volatile slot __attribute__((aligned(128)));
static const uint32_t small[10];
static uint32_t rounds;

extern uint32_t to_the_end(struct node *n, volatile uint32_t *other);
extern uint32_t in_range(volatile uint32_t *index, volatile uint32_t *other, const uint32_t *table);
extern uint32_t out_of_range(volatile uint32_t *index, volatile uint32_t *other, const uint32_t *table);
extern uint32_t through(struct node *volatile *pointer, volatile uint32_t *other, uint32_t *seen);
extern uint32_t moved(struct node *volatile *pointer, volatile uint32_t *other, uint32_t *seen);
__asm__(".text\n.globl _to_the_end, _in_range, _out_of_range, _through, _moved\n"
        ".align 4, 0x90\n_to_the_end: movq %rdi, %rax\n .align 4, 0x90\n1: movq (%rax), %rax\n testq %rax, %rax\n jne 1b\n movl (%rsi), %eax\n ret\n"
        ".align 4, 0x90\n_in_range: movl (%rdi), %eax\n cmpl $8, %eax\n ja 2f\n movl (%rdx,%rax,4), %eax\n jmp _in_range\n 2: movl (%rsi), %eax\n ret\n"
        ".align 4, 0x90\n_out_of_range: movl (%rdi), %eax\n cmpl $8, %eax\n jbe 2f\n movl (%rsi), %eax\n ret\n 2: movl (%rdx,%rax,4), %eax\n jmp _out_of_range\n"
        ".align 4, 0x90\n_through: movq (%rdi), %rax\n movl 8(%rax), %eax\n movl (%rsi), %ecx\n movl %eax, (%rdx)\n movl %ecx, %eax\n ret\n"
        ".align 4, 0x90\n_moved: movq (%rdi), %rax\n movl %eax, -8(%rsp)\n leaq 4(%rax), %rcx\n testq %rax, %rax\n je 1f\n addq $4, %rcx\n movl (%rcx), %eax\n"
        " movl (%rsi), %ecx\n movl %eax, (%rdx)\n movl %ecx, %eax\n ret\n 1: movl 8(%rax), %eax\n ret\n");

static void wait_room(uint32_t i) { while (i - tail.v > SLOTS - 1) {} }

/* a node points at itself until its data is there, then at nothing */
static void *end_writer(void *a)
{
    for (uint32_t i = 1; i <= rounds; ++i) {
        wait_room(i);
        data[i * 37 % SLOTS].v = i;
        nodes[i % SLOTS].next = NULL;
    }
    return a;
}

static uint32_t end_reader(void)
{
    uint32_t bad = 0;
    for (uint32_t i = 1; i <= rounds; ++i) {
        if (to_the_end(&nodes[i % SLOTS], &data[i * 37 % SLOTS].v) != i) ++bad;
        nodes[i % SLOTS].next = &nodes[i % SLOTS];
        tail.v = i;
    }
    return bad;
}

static void *range_writer(void *a)
{
    for (uint32_t i = 1; i <= rounds; ++i) {
        wait_room(i);
        data[i * 37 % SLOTS].v = i;
        flag[i % SLOTS].v = i + 8;
    }
    return a;
}

static uint32_t range_reader(uint32_t (*read)(volatile uint32_t *, volatile uint32_t *, const uint32_t *))
{
    uint32_t bad = 0;
    for (uint32_t i = 1; i <= rounds; ++i) {
        if (read(&flag[i % SLOTS].v, &data[i * 37 % SLOTS].v, small) != i) ++bad;
        flag[i % SLOTS].v = i & 7;
        tail.v = i;
    }
    return bad;
}

static uint32_t in_reader(void) { return range_reader(in_range); }
static uint32_t out_reader(void) { return range_reader(out_of_range); }

/* a number goes up in one place, then in a node, then the node is published */
static void *publisher(void *a)
{
    for (uint32_t i = 1; i <= rounds; ++i) {
        newest.v = i;
        nodes[i % SLOTS].v = i;
        slot = &nodes[i % SLOTS];
    }
    return a;
}

static uint32_t subscribe(uint32_t (*read)(struct node *volatile *, volatile uint32_t *, uint32_t *))
{
    uint32_t bad = 0, seen = 0, last = 0;
    while (last != rounds) {
        uint32_t now = read(&slot, &newest.v, &seen);
        if (now < seen || seen < last) ++bad;
        last = seen;
    }
    return bad;
}

static uint32_t subscriber(void) { return subscribe(through); }
static uint32_t subscriber_moved(void) { return subscribe(moved); }

static void run(const char *name, void *(*writer)(void *), uint32_t (*reader)(void))
{
    memset(data, 0, sizeof(data));
    memset(flag, 0, sizeof(flag));
    for (unsigned k = 0; k < SLOTS; ++k) nodes[k].next = &nodes[k], nodes[k].v = 0;
    tail.v = newest.v = 0;
    slot = &nodes[0];
    pthread_t thread;
    if (pthread_create(&thread, NULL, writer, NULL)) exit(1);
    uint32_t bad = reader();
    pthread_join(thread, NULL);
    if (bad) printf("%s: %u stale reads in %u\n", name, bad, rounds);
    else printf("%s: in order\n", name);
}

int main(void)
{
    rounds = 1000000;
    run("end of a list", end_writer, end_reader);
    run("index in range", range_writer, in_reader);
    run("index out of range", range_writer, out_reader);
    run("published node", publisher, subscriber);
    run("published node, moved", publisher, subscriber_moved);
    return 0;
}
