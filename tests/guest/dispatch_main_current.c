// framework: CoreFoundation
// Inside work for the main queue, that queue is the current one, with its values. So is a queue that hands its work on to it.
#include <CoreFoundation/CoreFoundation.h>
#include <dispatch/dispatch.h>
#include <stdio.h>
#include <stdlib.h>

static char key;
static dispatch_queue_t mine, apart;

static void tell(const char *what)
{
    dispatch_queue_t now = dispatch_get_current_queue();
    printf("%s: current is %s, value %d\n", what,
           now == dispatch_get_main_queue() ? "main" : now == mine ? "mine" : now == apart ? "apart" : "another",
           (int)(long)dispatch_get_specific(&key));
}

int main(void)
{
    mine = dispatch_queue_create("mine", NULL);
    apart = dispatch_queue_create("apart", NULL);
    dispatch_set_target_queue(mine, dispatch_get_main_queue());
    dispatch_queue_set_specific(dispatch_get_main_queue(), &key, (void *)7, NULL);
    dispatch_async(dispatch_get_main_queue(), ^{
        tell("main");
        dispatch_sync(apart, ^{ tell("a queue apart"); });
        dispatch_async(mine, ^{
            tell("a queue on main");
            dispatch_queue_set_specific(mine, &key, (void *)8, NULL);
            tell("with a value");
            dispatch_async(dispatch_get_global_queue(0, 0), ^{
                tell("a global queue");
                dispatch_sync(dispatch_get_main_queue(), ^{ tell("main from there"); });
                dispatch_sync(mine, ^{ tell("mine from there"); });
                exit(0);
            });
        });
    });
    CFRunLoopRun();
    return 1;
}
