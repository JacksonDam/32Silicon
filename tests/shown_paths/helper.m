// sdk: 10.6
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
#import <Cocoa/Cocoa.h>
#include <Carbon/Carbon.h>
#include <mach-o/dyld.h>
#include <stdlib.h>
#include <unistd.h>

#include "shown.h"

int main(int argc, char **argv)
{
    NSAutoreleasePool *pool = [NSAutoreleasePool new];
    if (argc < 3) return 1;
    shown = argv[1];
    char path[PATH_MAX];
    uint32_t size = sizeof(path);
    ProcessSerialNumber self = {0, kCurrentProcess};
    FSRef ref;
    say("executable path", _NSGetExecutablePath(path, &size) ? NULL : path);
    if (argv[0][0] == '/') say("argv[0]", argv[0]);
    say_name("bundle", [[NSBundle mainBundle] bundlePath]);
    say_name("executable", [[NSBundle mainBundle] executablePath]);
    say_ref("process", GetProcessBundleLocation(&self, &ref), &ref);
    if (chdir([[[[NSBundle mainBundle] bundlePath] stringByAppendingPathComponent:@"Contents"] fileSystemRepresentation])) return 2;
    say("getcwd", getcwd(path, sizeof(path)));
    say_name("currentDirectoryPath", [[NSFileManager defaultManager] currentDirectoryPath]);
    printf("%s: %d wrong\n", argv[2], wrong);
    [pool drain];
    return 0;
}
