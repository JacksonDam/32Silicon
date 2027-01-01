// sdk: 10.6
/* Administrators could make folders in /Library/Audio, as they could in /Library/Application Support. */
#import <Foundation/Foundation.h>
#include <CoreServices/CoreServices.h>
#include <dirent.h>
#include <stdio.h>
#include <sys/stat.h>
#include <unistd.h>

#define FOLDER "/Library/Audio/32Silicon test index"

static void look(const char *when)
{
    FSRef ref;
    struct stat st;
    BOOL folder = NO;
    BOOL there = [[NSFileManager defaultManager] fileExistsAtPath:@FOLDER isDirectory:&folder];
    printf("%s: stat %d, NSFileManager %d %d, FSPathMakeRef %d\n", when, stat(FOLDER, &st), there, folder,
           (int)FSPathMakeRef((const UInt8 *)FOLDER, &ref, NULL));
}

int main(void)
{
    NSAutoreleasePool *pool = [NSAutoreleasePool new];
    unlink(FOLDER "/index");
    rmdir(FOLDER);
    look("before");
    printf("made %d\n", [[NSFileManager defaultManager] createDirectoryAtPath:@FOLDER attributes:nil]);
    look("after");
    FILE *f = fopen(FOLDER "/index", "w");
    printf("a file in it %d\n", f != NULL);
    if (f) fputs("loops", f), fclose(f);
    NSString *read = [NSString stringWithContentsOfFile:@FOLDER "/index" encoding:NSUTF8StringEncoding error:NULL];
    printf("read %s\n", [read UTF8String]);
    printf("listed %d\n", [[[NSFileManager defaultManager] directoryContentsAtPath:@FOLDER] containsObject:@"index"]);
    printf("what is installed is seen %d\n", access("/Library/Audio/Plug-Ins/Components", R_OK) == 0);
    printf("removed %d %d\n", unlink(FOLDER "/index"), rmdir(FOLDER));
    look("at the end");
    [pool release];
    return 0;
}
