// sdk: 10.6
/* What macOS changed for every program, each with the system that did it: 10.7, 10.10 and 10.12. */
#import <Cocoa/Cocoa.h>
#include <crt_externs.h>
#include <mach-o/dyld.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <sys/xattr.h>

@interface NSWindow (Later)
- (BOOL)titlebarAppearsTransparent;
@end

static NSArray *macs_languages(void)
{
    NSMutableArray *found = [NSMutableArray array];
    char line[256], name[64];
    FILE *f = popen("defaults read -g AppleLanguages", "r");
    while (f && fgets(line, sizeof(line), f))
        if (sscanf(line, " \"%63[^\"]", name) == 1 || (strchr("()", line[0]) == NULL && sscanf(line, " %63[^,\n]", name) == 1))
            [found addObject:[NSString stringWithUTF8String:name]];
    if (f) pclose(f);
    return found;
}

static int old_names(NSArray *languages)
{
    NSArray *regions = [NSArray arrayWithObjects:@"pt-PT", @"en-GB", @"en-AU", @"en-CA", @"fr-CA", nil];
    for (NSString *name in languages)
        if ([name length] == 5 && [name characterAtIndex:2] == '-' && ![regions containsObject:name]) return 0;
    return [languages containsObject:@"en"];
}

static void rules(const char *file)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    [NSApplication sharedApplication];
    char path[1100], fork[16] = "";
    snprintf(path, sizeof(path), "%s/rsrc", file);
    FILE *f = fopen(path, "r");
    if (f) fread(fork, 1, 4, f), fclose(f);
    printf("  FILE/rsrc: %s\n", f ? fork : "no such file");
    snprintf(path, sizeof(path), "%s/..namedfork/rsrc", file);
    f = fopen(path, "r");
    if (f) fread(fork, 1, 4, f), fclose(f);
    printf("  FILE/..namedfork/rsrc: %s\n", f ? fork : "no such file");

    NSWindow *window = [[NSWindow alloc] initWithContentRect:NSMakeRect(100, 100, 300, 200) styleMask:NSTitledWindowMask
                                                     backing:NSBackingStoreBuffered defer:YES];
    NSView *content = [window contentView];
    [content setFrame:[[content superview] bounds]];
    printf("  a view over the title bar %s it\n", [window titlebarAppearsTransparent] ? "hides" : "is below");

    NSArray *languages = [[NSUserDefaults standardUserDefaults] objectForKey:@"AppleLanguages"];
    int now = atoi(getenv("S32_OS_VERSION") + 3) >= 12;
    printf("  languages: %s\n", now ? [languages isEqual:macs_languages()] ? "with their regions" : "?" : old_names(languages) ? "without regions" : "?");
    [pool drain];
}

int main(int argc, char **argv)
{
    if (argc > 1) return rules(argv[1]), 0;
    static const int systems[] = {6, 7, 9, 10, 11, 12};
    char self[1024], variable[32], file[1024];
    uint32_t size = sizeof(self);
    if (_NSGetExecutablePath(self, &size)) return 1;
    snprintf(file, sizeof(file), "%s/forked", getenv("TMPDIR"));
    FILE *f = fopen(file, "w");
    if (!f || fclose(f) || setxattr(file, XATTR_RESOURCEFORK_NAME, "fork", 4, 0, 0)) return 2;
    for (size_t k = 0; k < sizeof(systems) / sizeof(systems[0]); ++k) {
        snprintf(variable, sizeof(variable), "10.%d", systems[k]);
        setenv("S32_OS_VERSION", variable, 1);
        printf("%s\n", variable);
        fflush(stdout);
        char *args[] = {self, file, NULL};
        pid_t child;
        int status = 0;
        if (posix_spawn(&child, self, NULL, NULL, args, *_NSGetEnviron()) || waitpid(child, &status, 0) != child || status) return 3;
    }
    return 0;
}
