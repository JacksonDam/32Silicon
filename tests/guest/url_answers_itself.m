// sdk: 10.6
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
#import <Foundation/Foundation.h>
#include <stdio.h>
#include <unistd.h>

/* A URL that names a file by its path already is the answer when a program asks for such a URL. */
static void ask(NSString *text)
{
    NSURL *url = [NSURL URLWithString:text], *path = [url filePathURL], *standard = [url URLByStandardizingPath];
    CFErrorRef error = NULL;
    CFURLRef made = CFURLCreateFilePathURL(NULL, (CFURLRef)url, &error);
    printf("%s\n", [text UTF8String]);
    printf("  filePathURL %s, equal %d\n", [[path absoluteString] UTF8String], [path isEqual:url]);
    printf("  CFURLCreateFilePathURL %s, equal %d\n", made ? [[(NSURL *)made absoluteString] UTF8String] : "nothing", made && CFEqual(made, url));
    printf("  URLByStandardizingPath %s, equal to one made from that path %d\n", [[standard path] UTF8String],
           [standard isEqual:[NSURL fileURLWithPath:[standard path] isDirectory:[[standard absoluteString] hasSuffix:@"/"]]]);
}

static void hfs(const char *how, CFURLRef url)
{
    CFStringRef text = CFURLCopyFileSystemPath(url, kCFURLHFSPathStyle), posix = CFURLCopyFileSystemPath(url, kCFURLPOSIXPathStyle);
    printf("%s: %s and %s\n", how, [(NSString *)text UTF8String], [(NSString *)posix UTF8String]);
}

int main(void)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    ask(@"file:///usr/lib");
    ask(@"file:///usr/lib/");
    ask(@"file://localhost/usr/lib");
    ask(@"file://localhost/usr/lib/../bin/");

    NSURL *reference = [[NSURL fileURLWithPath:@"/usr/lib"] fileReferenceURL];
    printf("a reference: %s, equal %d\n", [[[reference filePathURL] path] UTF8String], [[reference filePathURL] isEqual:reference]);

    chdir("/usr");
    hfs("a relative path", CFURLCreateWithFileSystemPath(NULL, CFSTR("lib/data.txt"), kCFURLPOSIXPathStyle, false));
    CFURLRef base = CFURLCreateWithFileSystemPath(NULL, CFSTR("/usr/lib"), kCFURLPOSIXPathStyle, true);
    hfs("a path with a base", CFURLCreateWithFileSystemPathRelativeToBase(NULL, CFSTR("sub/data.txt"), kCFURLPOSIXPathStyle, false, base));
    [pool drain];
    return 0;
}
