// sdk: 10.6
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
#import <Cocoa/Cocoa.h>
#include <Carbon/Carbon.h>
#include <fcntl.h>
#include <limits.h>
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

int main(void)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    char tmp[PATH_MAX], path[PATH_MAX];
    if (!realpath(getenv("TMPDIR") ? getenv("TMPDIR") : "/tmp", tmp)) return 1;
    snprintf(real, sizeof(real), "%s/the place of the app", tmp);
    snprintf(shown, sizeof(shown), "%s/a link", tmp);
    mkdir(real, 0755);
    symlink(real, shown);
    snprintf(path, sizeof(path), "%s/One.bundle", real);
    mkdir(path, 0755);
    snprintf(path, sizeof(path), "%s/One.bundle/a.txt", real);
    FILE *f = fopen(path, "w");
    if (!f) return 1;
    fclose(f);
    setenv("S32_GUEST_FOLDER", real, 1);
    setenv("S32_SHOWN_FOLDER", shown, 1);
    if (chdir(real)) return 2;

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

    NSString *neighbour = [link stringByAppendingString:@" 2"];
    printf("a neighbour stays %d\n", [[neighbour stringByStandardizingPath] hasSuffix:@"/a link 2"]);
    [pool drain];
    return 0;
}
