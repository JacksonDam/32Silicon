// sdk: 10.6
// The log says whether a program's pictures are of one colour and whether their window can be seen, which commands it ran and which
// file it looked for in vain. The window is never shown.
#import <Cocoa/Cocoa.h>
#import <OpenGL/gl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

static void picture(NSOpenGLContext *context, int black)
{
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    if (!black) {
        glEnable(GL_SCISSOR_TEST);
        glScissor(20, 20, 30, 20);
        glClearColor(0, 1, 0, 1);
        glClear(GL_COLOR_BUFFER_BIT);
        glDisable(GL_SCISSOR_TEST);
    }
    [context flushBuffer];
}

static void look_for(const char *folder, const char *name)
{
    FSRef parent, found;
    UniChar text[64];
    UniCharCount length = strlen(name);
    for (UniCharCount k = 0; k < length; ++k) text[k] = (UniChar)name[k];
    FSPathMakeRef((const UInt8 *)folder, &parent, NULL);
    if (FSMakeFSRefUnicode(&parent, length, text, kTextEncodingUnknown, &found) != fnfErr) exit(1);
}

static int act(void)
{
    look_for(getenv("TMPDIR"), "language.000");
    system("true 'a disk image'");
    system("exit 3");
    NSAutoreleasePool *pool = [NSAutoreleasePool new];
    [NSApplication sharedApplication];
    NSOpenGLPixelFormatAttribute list[] = {NSOpenGLPFADoubleBuffer, NSOpenGLPFAColorSize, 24, 0};
    NSOpenGLPixelFormat *format = [[NSOpenGLPixelFormat alloc] initWithAttributes:list];
    NSOpenGLContext *context = [[NSOpenGLContext alloc] initWithFormat:format shareContext:nil];
    NSWindow *window = [[NSWindow alloc] initWithContentRect:NSMakeRect(100, 100, 320, 200) styleMask:NSBorderlessWindowMask
                                                     backing:NSBackingStoreBuffered defer:NO];
    [context setView:[window contentView]];
    [context makeCurrentContext];
    for (int k = 1; k <= 900; ++k) {
        picture(context, k < 600);
        if (k % 300 == 0) [[NSRunLoop currentRunLoop] runUntilDate:[NSDate dateWithTimeIntervalSinceNow:0.2]];
    }
    [pool drain];
    return 0;
}

int main(int argc, char **argv)
{
    if (argc == 2) return act();
    char runtime[1024] = "", folder[1024], command[4096], path[1200], line[4096];
    FILE *f = popen("ps -o comm= -p $PPID", "r");
    if (!f || !fgets(runtime, sizeof(runtime), f)) return 1;
    pclose(f);
    runtime[strcspn(runtime, "\n")] = 0;
    if (!realpath(getenv("TMPDIR"), path)) return 2;
    snprintf(folder, sizeof(folder), "%s/Seen game", path);
    snprintf(command, sizeof(command), "mkdir -p '%s/32Silicon' && cp '%s' '%s/32Silicon/game' && ln -s '%s' '%s/game'", folder, argv[0], folder, runtime, folder);
    if (system(command)) return 3;
    unsetenv("S32_NO_LOG_FILE");
    unsetenv("S32_RECORD");
    unsetenv("S32_RECORD_PID");
    snprintf(command, sizeof(command), "'%s/game' go 2>/dev/null", folder);
    fflush(stdout);
    int status = system(command);
    printf("ended with %d\n", WEXITSTATUS(status));
    snprintf(path, sizeof(path), "%s/Library/Logs/32Silicon/Seen game.log", getenv("HOME"));
    f = fopen(path, "r");
    while (f && fgets(line, sizeof(line), f)) {
        char *text = strstr(line, "32silicon: picture ");
        if (!text) text = strstr(line, "32silicon: the program ran ");
        if (text) printf("%s", text + 11);
    }
    if (f) fclose(f);
    char record[65536] = "";
    snprintf(path, sizeof(path), "%s/Library/Logs/32Silicon/Seen game.record.json", getenv("HOME"));
    f = fopen(path, "r");
    if (f) record[fread(record, 1, sizeof(record) - 1, f)] = 0;
    printf("noted: the file %d, the command %d\n", strstr(record, "language.000, which is not there") != NULL, strstr(record, "ran exit 3, which ended with status 3") != NULL);
    return 0;
}
