// framework: Foundation
// A program that catches an exception at its start and ends leaves a record of it.
#import <Foundation/Foundation.h>
#include <spawn.h>
#include <sys/wait.h>

extern char **environ;

int main(int argc, char **argv)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    if (argc > 1) {
        @try {
            [NSException raise:@"NoRenderer" format:@"error %d", 5];
        } @catch (NSException *e) {
            printf("%s\n", [[e name] UTF8String]);
        }
        @try {
            [[NSArray array] objectAtIndex:3];
        } @catch (NSException *e) {
            printf("%s\n", [[e name] UTF8String]);
        }
        @try {
            @throw @"text";
        } @catch (id e) {
            printf("%s\n", [e UTF8String]);
        }
        return 3;
    }
    NSString *record = [NSTemporaryDirectory() stringByAppendingPathComponent:@"noted.json"];
    setenv("S32_RECORD", [record fileSystemRepresentation], 1);
    unsetenv("S32_RECORD_PID");
    char *arguments[] = {argv[0], "start", NULL};
    pid_t pid;
    int status = 0;
    fflush(stdout);
    if (posix_spawn(&pid, argv[0], NULL, NULL, arguments, environ)) return 1;
    waitpid(pid, &status, 0);
    printf("ended with %d\n", WEXITSTATUS(status));
    NSString *text = [NSString stringWithContentsOfFile:record encoding:NSUTF8StringEncoding error:NULL];
    NSRange start = [text rangeOfString:@"\"notes\": ["], end = [text rangeOfString:@"], \"crash\""];
    if (!start.length || !end.length) return 2;
    NSUInteger from = NSMaxRange(start);
    NSString *notes = [text substringWithRange:NSMakeRange(from, end.location - from)];
    for (NSString *note in [notes componentsSeparatedByString:@"\", \""])
        printf("%s\n", [[note hasPrefix:@"\"threw an object"] || [note hasPrefix:@"threw an object"] ? @"threw an object" : [note substringToIndex:MIN([note length], 38)] UTF8String]);
    [pool drain];
    return 0;
}
