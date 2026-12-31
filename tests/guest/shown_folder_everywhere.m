// sdk: 10.6
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
#import <Cocoa/Cocoa.h>
#include <Carbon/Carbon.h>
#include <fcntl.h>
#include <limits.h>
#include <objc/runtime.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/attr.h>
#include <sys/stat.h>
#include <unistd.h>

/* The folder of an exported app goes by a link. Functions that find out where a file is are to name that link too. */
static char real[PATH_MAX], shown[PATH_MAX];

static void say(const char *how, const char *path)
{
    const char *end = "nothing";
    if (path && !strncmp(path, shown, strlen(shown))) end = path + strlen(shown);
    else if (path) end = strncmp(path, real, strlen(real)) ? "elsewhere" : "the real folder";
    printf("%s: %s\n", how, *end ? end : "the folder");
}

static void say_url(const char *how, NSURL *url) { say(how, [url path] ? [[url path] fileSystemRepresentation] : NULL); }

/* to the system's answer by super, and by the name that it has after an exchange */
@interface Bundle : NSBundle
@end
@implementation Bundle
- (NSString *)bundlePath { return [super bundlePath]; }
- (NSString *)pathForResource:(NSString *)name ofType:(NSString *)type { return [super pathForResource:name ofType:type]; }
@end

@interface NSBundle (Exchanged)
@end
@implementation NSBundle (Exchanged)
- (NSString *)other_executablePath { return [self other_executablePath]; }
@end

static const char *const items[] = {"", "/One.bundle", "/One.bundle/One", "/One.bundle/a.txt", "/Two.bundle", "/Two.bundle/a.txt"};
enum { ITEMS = sizeof(items) / sizeof(items[0]) };

static int look(const char *place)
{
    char tmp[PATH_MAX], path[PATH_MAX];
    if (!realpath(place, tmp)) return 1;
    snprintf(real, sizeof(real), "%s/the place of the app %d", tmp, getpid());
    snprintf(shown, sizeof(shown), "%s/a link %d", tmp, getpid());
    symlink(real, shown);
    for (int k = 0; k < ITEMS; ++k) {
        const char *name = strrchr(items[k], '/');
        int file = name && !strstr(name, ".bundle");
        snprintf(path, sizeof(path), "%s%s", real, items[k]);
        if (file ? close(open(path, O_CREAT | O_WRONLY, 0755)) : mkdir(path, 0755)) return 2;
    }
    setenv("S32_GUEST_FOLDER", real, 1);
    setenv("S32_SHOWN_FOLDER", shown, 1);
    if (chdir(real)) return 3;

    NSFileManager *files = [NSFileManager defaultManager];
    say("currentDirectoryPath", [[files currentDirectoryPath] fileSystemRepresentation]);
    say("NSTask", [[[[[NSTask alloc] init] autorelease] currentDirectoryPath] fileSystemRepresentation]);
    say_url("relative NSURL", [[NSURL fileURLWithPath:@"One.bundle"] absoluteURL]);
    CFURLRef relative = CFURLCreateWithFileSystemPath(NULL, CFSTR("One.bundle"), kCFURLPOSIXPathStyle, true);
    say("relative CFURL", CFURLGetFileSystemRepresentation(relative, true, (UInt8 *)path, sizeof(path)) ? path : NULL);

    int fd = open("One.bundle/a.txt", O_RDONLY);
    say("F_GETPATH", fcntl(fd, F_GETPATH, path) ? NULL : path);
    struct attrlist list = {ATTR_BIT_MAP_COUNT, 0, ATTR_CMN_NAME | ATTR_CMN_FULLPATH, 0, 0, 0, 0};
    struct {
        uint32_t length;
        attrreference_t name, path;
        char text[PATH_MAX];
    } got;
    int r = fgetattrlist(fd, &list, &got, sizeof(got), 0);
    say("fgetattrlist", r ? NULL : (char *)&got.path + got.path.attr_dataoffset);
    printf("  name %s, length right %d\n", (char *)&got.name + got.name.attr_dataoffset,
           got.path.attr_length == strlen((char *)&got.path + got.path.attr_dataoffset) + 1);

    NSString *folder = [files stringWithFileSystemRepresentation:real length:strlen(real)];
    NSString *link = [files stringWithFileSystemRepresentation:shown length:strlen(shown)];
    say("stringByStandardizingPath", [[[link stringByAppendingPathComponent:@"One.bundle/../One.bundle/a.txt"] stringByStandardizingPath] fileSystemRepresentation]);
    say_url("URLByStandardizingPath", [[NSURL fileURLWithPath:[link stringByAppendingPathComponent:@"One.bundle/../One.bundle"]] URLByStandardizingPath]);
    NSBundle *bundle = [NSBundle bundleWithPath:[folder stringByAppendingPathComponent:@"One.bundle"]];
    say("bundlePath", [[bundle bundlePath] fileSystemRepresentation]);
    say("resourcePath", [[bundle resourcePath] fileSystemRepresentation]);
    say("pathForResource", [[bundle pathForResource:@"a" ofType:@"txt"] fileSystemRepresentation]);
    say_url("URLForResource", [bundle URLForResource:@"a" withExtension:@"txt"]);

    say("executablePath after an exchange", [[bundle executablePath] fileSystemRepresentation]);
    Bundle *other = [[[Bundle alloc] initWithPath:[folder stringByAppendingPathComponent:@"Two.bundle"]] autorelease];
    say("bundlePath by super", [[other bundlePath] fileSystemRepresentation]);
    say("pathForResource by super", [[other pathForResource:@"a" ofType:@"txt"] fileSystemRepresentation]);

    NSURL *file = [NSURL fileURLWithPath:[link stringByAppendingPathComponent:@"One.bundle/a.txt"]], *parent = nil;
    say_url("fileReferenceURL", [file fileReferenceURL]);
    say_url("filePathURL", [[file fileReferenceURL] filePathURL]);
    [file getResourceValue:&parent forKey:NSURLParentDirectoryURLKey error:NULL];
    say_url("the parent", parent);
    NSData *bookmark = [file bookmarkDataWithOptions:0 includingResourceValuesForKeys:nil relativeToURL:nil error:NULL];
    say_url("a bookmark", [NSURL URLByResolvingBookmarkData:bookmark options:0 relativeToURL:nil bookmarkDataIsStale:NULL error:NULL]);
    CFURLRef made = CFURLCreateByResolvingBookmarkData(NULL, (CFDataRef)bookmark, 0, NULL, NULL, NULL, NULL);
    say_url("a bookmark through Core Foundation", (NSURL *)made);
    CFURLRef reference = CFURLCreateFileReferenceURL(NULL, (CFURLRef)file, NULL);
    say_url("CFURLCreateFilePathURL", (NSURL *)CFURLCreateFilePathURL(NULL, reference, NULL));
    CFTypeRef value = NULL;
    CFURLCopyResourcePropertyForKey((CFURLRef)file, kCFURLParentDirectoryURLKey, &value, NULL);
    say_url("the parent through Core Foundation", (NSURL *)value);

    CFStringRef hfs = CFURLCopyFileSystemPath(relative, kCFURLHFSPathStyle);
    printf("the relative CFURL as an HFS path %s\n", [(NSString *)hfs UTF8String]);
    int seen = 0;
    NSString *bare = [link hasPrefix:@"/private/"] ? [link substringFromIndex:8] : link;
    for (NSURL *item in [files contentsOfDirectoryAtURL:[NSURL fileURLWithPath:bare] includingPropertiesForKeys:nil options:0 error:NULL])
        ++seen, say_url("in the folder", item);
    printf("a folder %d, items %d\n", [[[files attributesOfItemAtPath:bare error:NULL] fileType] isEqualToString:NSFileTypeDirectory], seen);

    NSString *neighbour = [link stringByAppendingString:@" 2"];
    printf("a neighbour stays %d\n", [[neighbour stringByStandardizingPath] hasSuffix:[[link lastPathComponent] stringByAppendingString:@" 2"]]);

    chdir("/");
    for (int k = ITEMS; k-- > 0;) {
        snprintf(path, sizeof(path), "%s%s", real, items[k]);
        remove(path);
    }
    unlink(shown);
    return 0;
}

int main(void)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    method_exchangeImplementations(class_getInstanceMethod([NSBundle class], @selector(executablePath)),
                                   class_getInstanceMethod([NSBundle class], @selector(other_executablePath)));
    int r = look(getenv("TMPDIR") ? getenv("TMPDIR") : "/tmp");
    if (r) return r;
    /* Foundation leaves /private out of paths there */
    printf("in /private\n");
    char place[PATH_MAX];
    r = confstr(_CS_DARWIN_USER_TEMP_DIR, place, sizeof(place)) ? look(place) : 4;
    [pool drain];
    return r;
}
