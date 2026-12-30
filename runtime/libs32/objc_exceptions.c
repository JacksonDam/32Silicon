#include <pthread.h>
#include <setjmp.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

typedef struct objc_object *id;
typedef struct objc_selector *SEL;
typedef struct objc_class *Class;

extern id objc_msgSend(id self, SEL op, ...);
extern SEL sel_registerName(const char *name);
extern int s32_objc_nesting(void);
extern void s32_objc_escape(id exception, int handler_depth);
extern void s32_objc_report_uncaught(id exception);
extern void s32_objc_note_caught(id exception);

typedef struct {
    int buf[18];
    void *pointers[4];
} LocalExceptionData;

typedef void NSUncaughtExceptionHandler(id exception);

static pthread_key_t top_key;
static pthread_once_t top_once = PTHREAD_ONCE_INIT;
static NSUncaughtExceptionHandler *uncaught_handler;

static void make_key(void)
{
    pthread_key_create(&top_key, NULL);
}

static LocalExceptionData *top(void)
{
    pthread_once(&top_once, make_key);
    return pthread_getspecific(top_key);
}

static void set_top(LocalExceptionData *data)
{
    pthread_once(&top_once, make_key);
    pthread_setspecific(top_key, data);
}

void objc_exception_try_enter(void *local)
{
    LocalExceptionData *data = local;
    data->pointers[0] = 0;
    data->pointers[1] = top();
    data->pointers[2] = (void *)(intptr_t)s32_objc_nesting();
    set_top(data);
}

void objc_exception_try_exit(void *local)
{
    LocalExceptionData *data = local;
    set_top(data->pointers[1]);
}

id objc_exception_extract(void *local)
{
    return ((LocalExceptionData *)local)->pointers[0];
}

int objc_exception_match(Class exception_class, id exception)
{
    if (!exception_class || !exception) return 0;
    return objc_msgSend(exception, sel_registerName("isKindOfClass:"), exception_class) != 0;
}

void objc_exception_throw(id exception)
{
    LocalExceptionData *data = top();
    if (!data) {
        if (uncaught_handler) uncaught_handler(exception);
        s32_objc_report_uncaught(exception);
        abort();
    }
    s32_objc_note_caught(exception);
    int depth = (int)(intptr_t)data->pointers[2];
    if (depth != s32_objc_nesting()) s32_objc_escape(exception, depth);
    set_top(data->pointers[1]);
    data->pointers[0] = exception;
    _longjmp(data->buf, 1);
}

void _NSAddHandler2(void *handler)
{
    objc_exception_try_enter(handler);
}

void _NSRemoveHandler2(void *handler)
{
    objc_exception_try_exit(handler);
}

id _NSExceptionObjectFromHandler2(void *handler)
{
    return objc_exception_extract(handler);
}

void s32_objc_set_uncaught_handler(void (*handler)(id exception))
{
    uncaught_handler = handler;
}

void NSSetUncaughtExceptionHandler(NSUncaughtExceptionHandler *handler)
{
    uncaught_handler = handler;
}

NSUncaughtExceptionHandler *NSGetUncaughtExceptionHandler(void)
{
    return uncaught_handler;
}
