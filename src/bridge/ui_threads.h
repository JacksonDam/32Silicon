#ifndef S32_UI_THREADS_H
#define S32_UI_THREADS_H

#include <objc/objc.h>

/* What a message to an object of the user interface needs when another thread sends it */
enum {
    UI_KIND = 31,       /* which object, see ui_threads.m */
    UI_CHANGES = 32,    /* the main thread has to do it once the object is in use */
    UI_ONLY_THERE = 64, /* it raises anywhere else in any case, so a call with a result waits as long as it takes */
    UI_STAYS = 128,     /* the call lasts until the user is done, also without a result */
    UI_WAITS = 256,     /* AppKit waits for the main thread in it once the program has launched, in use or not */
    UI_LOADS = 512,     /* it loads a window first, see s32_ui_load_window */
};

int s32_ui_rule(Class cls, SEL sel);
int s32_ui_in_use(int rule, id target);
void s32_ui_load_window(id target);
void s32_ui_launched(void);
void s32_ui_threads_install(void);
void s32_label_width_install(void);
void s32_silent_servers_install(void);

#endif
