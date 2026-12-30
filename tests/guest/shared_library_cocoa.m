// sdk: 10.6
/* A program that may write to /Library/Application Support saves there with NSFileManager, NSData and the others, and finds it
   again. Files made with C functions and with Cocoa are the same ones. */
#import <Foundation/Foundation.h>
#include <dirent.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define SHARED @"/Library/Application Support"
#define FOLDER "/Library/Application Support/32Silicon cocoa folder"

static NSString *at(NSString *name) { return [@FOLDER stringByAppendingPathComponent:name]; }

static int count(NSString *path) { return (int)[[NSData dataWithContentsOfFile:path] length]; }

int main(void)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    NSFileManager *files = [NSFileManager defaultManager];
    NSData *data = [NSData dataWithBytes:"abc" length:3];
    NSError *error = nil;
    BOOL folder = NO;
    struct stat st;
    [files removeItemAtPath:@FOLDER error:NULL];
    printf("before: %d, may write %d %d\n", [files fileExistsAtPath:@FOLDER], access([SHARED fileSystemRepresentation], W_OK) == 0,
           [files isWritableFileAtPath:SHARED]);

    printf("made %d", [files createDirectoryAtPath:at(@"a/b") withIntermediateDirectories:YES attributes:nil error:&error]);
    printf(", there %d %d", [files fileExistsAtPath:@FOLDER isDirectory:&folder], folder);
    printf(", for C %d\n", stat(FOLDER "/a/b", &st));

    int fd = open(FOLDER "/c.txt", O_CREAT | O_WRONLY, 0644);
    printf("from C %d", (int)write(fd, "hello", 5));
    close(fd);
    printf(", there %d, readable %d, writable %d, size %d\n", [files fileExistsAtPath:at(@"c.txt")],
           [files isReadableFileAtPath:at(@"c.txt")], [files isWritableFileAtPath:at(@"c.txt")],
           (int)[[files attributesOfItemAtPath:at(@"c.txt") error:NULL] fileSize]);

    printf("data %d %d", [data writeToFile:at(@"d1") atomically:YES], [data writeToFile:at(@"d2") atomically:NO]);
    printf(", by url %d", [data writeToURL:[NSURL fileURLWithPath:at(@"d3")] atomically:YES]);
    printf(", string %d", [@"text" writeToFile:at(@"s") atomically:YES encoding:NSUTF8StringEncoding error:&error]);
    printf(", dictionary %d", [[NSDictionary dictionaryWithObject:@"v" forKey:@"k"] writeToFile:at(@"p") atomically:YES]);
    printf(", file %d", [files createFileAtPath:at(@"f") contents:data attributes:nil]);
    printf(", archive %d\n", [NSKeyedArchiver archiveRootObject:@"kept" toFile:at(@"k")]);
    printf("read %d %d %d %d", count(at(@"d1")), count(at(@"d2")), count(at(@"d3")), count(at(@"f")));
    printf(" %s", [[NSString stringWithContentsOfFile:at(@"s") encoding:NSUTF8StringEncoding error:NULL] UTF8String]);
    printf(" %s", [[[NSDictionary dictionaryWithContentsOfFile:at(@"p")] objectForKey:@"k"] UTF8String]);
    printf(" %s\n", [[NSKeyedUnarchiver unarchiveObjectWithFile:at(@"k")] UTF8String]);

    NSFileHandle *handle = [NSFileHandle fileHandleForWritingAtPath:at(@"d1")];
    [handle seekToEndOfFile];
    [handle writeData:data];
    [handle closeFile];
    NSOutputStream *stream = [NSOutputStream outputStreamToFileAtPath:at(@"o") append:NO];
    [stream open];
    printf("handle %d, stream %d", count(at(@"d1")), (int)[stream write:(const uint8_t *)"four" maxLength:4]);
    [stream close];
    printf(" %d\n", count(at(@"o")));

    printf("copy %d, move %d %d", [files copyItemAtPath:at(@"d1") toPath:at(@"a/d4") error:NULL],
           [files moveItemAtPath:at(@"d2") toPath:at(@"a/d5") error:NULL], [files fileExistsAtPath:at(@"d2")]);
    printf(", the same %d, attributes %d", [files contentsEqualAtPath:at(@"d1") andPath:at(@"a/d4")],
           [files setAttributes:[NSDictionary dictionaryWithObject:[NSNumber numberWithInt:0600] forKey:NSFilePosixPermissions]
                   ofItemAtPath:at(@"a/d4")
                          error:NULL]);
    printf(" %o\n", stat(FOLDER "/a/d4", &st) ? 0 : st.st_mode & 0777);

    NSArray *names = [[files contentsOfDirectoryAtPath:@FOLDER error:NULL] sortedArrayUsingSelector:@selector(compare:)];
    printf("names %s\n", [[names componentsJoinedByString:@" "] UTF8String]);
    int below = 0;
    for (NSString *name in [files enumeratorAtPath:@FOLDER]) below += [name hasPrefix:@"a"];
    printf("below %d, all %d, urls %d\n", below, (int)[[files subpathsOfDirectoryAtPath:@FOLDER error:NULL] count],
           (int)[[files contentsOfDirectoryAtURL:[NSURL fileURLWithPath:@FOLDER]
                      includingPropertiesForKeys:nil
                                         options:0
                                           error:NULL] count]);

    DIR *shared = opendir([SHARED fileSystemRepresentation]);
    int mine = 0, installed_ones = 0;
    for (struct dirent *e; shared && (e = readdir(shared));) {
        mine += !strcmp(e->d_name, "32Silicon cocoa folder");
        installed_ones += !strcmp(e->d_name, "CrashReporter");
    }
    closedir(shared);
    printf("the shared folder lists it %d %d, for C %d with the installed %d\n",
           [[files contentsOfDirectoryAtPath:SHARED error:NULL] containsObject:@"32Silicon cocoa folder"],
           [[files directoryContentsAtPath:SHARED] containsObject:@"32Silicon cocoa folder"], mine, installed_ones);

    printf("work in it %d", [files changeCurrentDirectoryPath:SHARED]);
    printf(" %d", [files fileExistsAtPath:@"32Silicon cocoa folder/a/d5"]);
    printf(" %d\n", [files changeCurrentDirectoryPath:@"/"]);
    printf("removed %d", [files removeItemAtPath:at(@"c.txt") error:NULL]);
    printf(" %d", [files removeItemAtPath:@FOLDER error:NULL]);
    printf(", there %d, for C %d\n", [files fileExistsAtPath:@FOLDER], stat(FOLDER, &st));

    NSString *installed = [SHARED stringByAppendingPathComponent:@"CrashReporter"];
    printf("an installed one %d, others in the folder %d\n", [files fileExistsAtPath:installed],
           [[files contentsOfDirectoryAtPath:SHARED error:NULL] containsObject:@"CrashReporter"]);
    [pool release];
    return 0;
}
