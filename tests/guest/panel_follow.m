// sdk: 10.6
// S32_INPUT_FOLLOW answers a panel by a line that is written while the panel waits.
#import <Cocoa/Cocoa.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

static void *answer(void *path)
{
    usleep(500000);
    FILE *f = fopen(path, "a");
    fputs("panel:/etc/hosts\n", f);
    fclose(f);
    return NULL;
}

int main(int argc, char **argv)
{
    char *path = getenv("S32_INPUT_FOLLOW");
    if (!path) {
        char name[1024];
        snprintf(name, sizeof(name), "%s/follow-%d", getenv("TMPDIR"), (int)getpid());
        fclose(fopen(name, "w"));
        setenv("S32_INPUT_FOLLOW", name, 1);
        execl(argv[0], argv[0], (char *)NULL);
        return 1;
    }
    [NSAutoreleasePool new];
    [NSApplication sharedApplication];
    [NSApp finishLaunching];
    pthread_t thread;
    pthread_create(&thread, NULL, answer, path);
    NSOpenPanel *panel = [NSOpenPanel openPanel];
    int result = (int)[panel runModal];
    printf("panel %d %s\n", result, result ? [[panel filename] UTF8String] : "-");
    unlink(path);
    return 0;
}
