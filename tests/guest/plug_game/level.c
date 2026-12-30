/* the game library of an id Tech 3 game: events and classes register themselves while it loads, and shutting down leaves
   things in a state that only a fresh copy can start from */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { EVENTS = 300, CLASSES = 60, RESPONSES = 40 };

struct response {
    int *event;
    void (*call)(int);
};
struct class_def {
    struct response responses[RESPONSES + 1];
    void (***lookup)(int);
    struct class_def *next;
};

extern void *__dso_handle;
int __cxa_atexit(void (*function)(void *), void *argument, void *library);

static int numbers[EVENTS], levels, sum;
static char **events;
static int event_count;
static struct class_def classes[CLASSES], *first_class;
static char big[300000];

static void touched(int by) { sum += by; }
static void damaged(int by) { sum += 2 * by; }

static int add_event(const char *name)
{
    events = realloc(events, (size_t)(event_count + 1) * sizeof(*events));
    events[event_count] = strdup(name);
    return event_count++;
}

static void class_gone(void *argument)
{
    struct class_def *c = argument;
    free(c->lookup);
    c->lookup = NULL;
    first_class = NULL;
}

__attribute__((constructor)) static void start(void)
{
    char name[32];
    for (int k = 0; k < EVENTS; ++k) {
        snprintf(name, sizeof(name), "event%d", k);
        numbers[k] = add_event(name);
    }
    for (int k = 0; k < CLASSES; ++k) {
        struct class_def *c = &classes[k];
        for (int r = 0; r < RESPONSES; ++r) c->responses[r] = (struct response){&numbers[(k + 7 * r) % EVENTS], r & 1 ? touched : damaged};
        c->next = first_class;
        first_class = c;
        __cxa_atexit(class_gone, c, &__dso_handle);
    }
}

__attribute__((destructor)) static void end(void) { printf("    ends after %d\n", levels); }

int level_init(void)
{
    int fresh = !levels && !big[sizeof(big) - 1] && !big[0];
    big[0] = big[sizeof(big) - 1] = 1;
    ++levels;
    for (struct class_def *c = first_class; c; c = c->next) {
        free(c->lookup);
        c->lookup = calloc((size_t)event_count, sizeof(*c->lookup));
        char *set = calloc((size_t)event_count, sizeof(int));
        for (struct response *r = c->responses; r->event; ++r) {
            if (set[*r->event * 4]) continue;
            set[*r->event * 4] = 1;
            c->lookup[*r->event] = &r->call;
        }
        free(set);
    }
    return fresh ? event_count : -event_count;
}

int level_run(void)
{
    int calls = 0;
    for (struct class_def *c = first_class; c; c = c->next)
        for (int k = 0; k < event_count; ++k)
            if (c->lookup[k]) {
                (*c->lookup[k])(k);
                ++calls;
            }
    return calls;
}

void level_shutdown(void)
{
    for (int k = 0; k < event_count; ++k) free(events[k]);
    free(events);
    events = NULL;
    event_count = 0;
}
