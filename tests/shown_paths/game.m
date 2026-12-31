// sdk: 10.6
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
/* game SHOWN REAL [OLD]: every way to a path has to give the shown one, whichever one it began with */
#import <Cocoa/Cocoa.h>
#include <Carbon/Carbon.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <libproc.h>
#include <mach-o/dyld.h>
#include <objc/runtime.h>
#include <spawn.h>
#include <stdlib.h>
#include <sys/attr.h>
#include <sys/sysctl.h>
#include <sys/wait.h>
#include <unistd.h>

#include "shown.h"

extern char **environ;
extern Class library_class(void);

@interface InGame : NSObject
@end
@implementation InGame
@end

static NSString *text(const char *path) { return [[NSFileManager defaultManager] stringWithFileSystemRepresentation:path length:strlen(path)]; }

static void say_cf(const char *how, CFURLRef url)
{
    char path[PATH_MAX];
    say(how, url && CFURLGetFileSystemRepresentation(url, true, (UInt8 *)path, sizeof(path)) ? path : NULL);
    if (url) CFRelease(url);
}

static void the_program(char **argv)
{
    char path[PATH_MAX];
    uint32_t size = sizeof(path);
    say("_NSGetExecutablePath", _NSGetExecutablePath(path, &size) ? NULL : path);
    say("argv[0]", argv[0]);
    say("image name", _dyld_get_image_name(0));
    Dl_info info = {0};
    say("dladdr", dladdr((void *)the_program, &info) ? info.dli_fname : NULL);
    void *library = dlopen("@executable_path/../Frameworks/liblibrary.dylib", RTLD_NOLOAD);
    say("dladdr in a library", library && dladdr(dlsym(library, "library_class"), &info) ? info.dli_fname : NULL);
    void *again = library ? dlopen(info.dli_fname, RTLD_NOLOAD) : NULL;
    say("  loaded by that name", again == library ? info.dli_fname : NULL);
    const struct mach_header *header = NSAddImage(info.dli_fname, NSADDIMAGE_OPTION_RETURN_ONLY_IF_LOADED | NSADDIMAGE_OPTION_RETURN_ON_ERROR);
    say("  NSAddImage", header ? info.dli_fname : NULL);
    int found = 0;
    for (uint32_t k = 0; k < _dyld_image_count(); ++k)
        if (strstr(_dyld_get_image_name(k), "liblibrary")) say("image name of a library", _dyld_get_image_name(k)), ++found;
    if (found != 1) say("the library", NULL);
    say("class_getImageName", class_getImageName(library_class()));
    unsigned names = 0;
    const char **classes = objc_copyClassNamesForImage(class_getImageName(library_class()), &names);
    if (names != 1 || strcmp(classes[0], "InLibrary")) say("objc_copyClassNamesForImage", NULL);
    free(classes);
    say("proc_pidpath", proc_pidpath(getpid(), path, sizeof(path)) > 0 ? path : NULL);
    int mib[] = {CTL_KERN, KERN_PROCARGS2, getpid()}, most = 0;
    size_t length = sizeof(most);
    if (sysctl((int[]){CTL_KERN, KERN_ARGMAX}, 2, &most, &length, NULL, 0)) return;
    char *args = malloc(length = (size_t)most);
    say("KERN_PROCARGS2", sysctl(mib, 3, args, &length, NULL, 0) ? NULL : args + sizeof(int));
    free(args);
    say_name("NSProcessInfo", [[[NSProcessInfo processInfo] arguments] objectAtIndex:0]);

    ProcessSerialNumber self = {0, kCurrentProcess};
    FSRef ref;
    FSSpec spec;
    ProcessInfoRec record = {.processInfoLength = sizeof(record), .processAppSpec = &spec};
    say_ref("GetProcessBundleLocation", GetProcessBundleLocation(&self, &ref), &ref);
    OSStatus error = GetProcessInformation(&self, &record);
    if (!error) error = FSpMakeFSRef(&spec, &ref);
    say_ref("GetProcessInformation", error, &ref);
    NSDictionary *process = [(NSDictionary *)ProcessInformationCopyDictionary(&self, kProcessDictionaryIncludeAllInformationMask) autorelease];
    if (process) say_name("ProcessInformationCopyDictionary", [process objectForKey:@"BundlePath"]);
    if (process) say_name("  the executable", [process objectForKey:@"CFBundleExecutable"]);

    NSString *identifier = [[NSBundle mainBundle] bundleIdentifier];
    NSRunningApplication *me = [NSRunningApplication currentApplication];
    say_url("NSRunningApplication", [me bundleURL]);
    say_url("  the executable", [me executableURL]);
    if (![[me bundleIdentifier] isEqualToString:identifier]) say("  the identifier", NULL);
    say_ref("LSFindApplicationForInfo", LSFindApplicationForInfo(kLSUnknownCreator, (CFStringRef)identifier, NULL, &ref, NULL), &ref);
    say_name("absolutePathForAppBundleWithIdentifier", [[NSWorkspace sharedWorkspace] absolutePathForAppBundleWithIdentifier:identifier]);
    say_url("URLForApplicationWithBundleIdentifier", [[NSWorkspace sharedWorkspace] URLForApplicationWithBundleIdentifier:identifier]);
}

static void the_folder(const char *start)
{
    char path[PATH_MAX], data[] = "data.txt";
    snprintf(path, sizeof(path), "%s/Contents/Resources", start);
    if (chdir(path)) return say("chdir", NULL);
    say("getcwd", getcwd(path, sizeof(path)));
    say("getwd", getwd(path));
    say("realpath", realpath(data, path));
    say("realpath of ..", realpath("..", path));
    say_name("NSFileManager currentDirectoryPath", [[NSFileManager defaultManager] currentDirectoryPath]);
    say_name("NSTask currentDirectoryPath", [[[NSTask new] autorelease] currentDirectoryPath]);
    say_url("a relative NSURL", [[NSURL fileURLWithPath:text(data)] absoluteURL]);
    CFURLRef relative = CFURLCreateWithFileSystemPath(NULL, CFSTR("data.txt"), kCFURLPOSIXPathStyle, false);
    say_cf("a relative CFURL made absolute", CFURLCopyAbsoluteURL(relative));
    CFStringRef hfs = CFURLCopyFileSystemPath(relative, kCFURLHFSPathStyle);
    if (CFStringCompare(hfs, CFSTR(":data.txt"), 0)) say("a relative CFURL as an HFS path", NULL);
    CFRelease(hfs);
    say_cf("a relative CFURL", relative);
    FSRef ref;
    FSSpec spec;
    say_ref("FSPathMakeRef", FSPathMakeRef((const UInt8 *)data, &ref, NULL), &ref);
    OSStatus error = FSMakeFSSpec(0, 0, (ConstStr255Param)"\x8" "data.txt", &spec);
    if (!error) error = FSpMakeFSRef(&spec, &ref);
    say_ref("FSMakeFSSpec", error, &ref);
    int fd = open(data, O_RDONLY);
    say("F_GETPATH", fcntl(fd, F_GETPATH, path) ? NULL : path);
    struct attrlist list = {ATTR_BIT_MAP_COUNT, 0, ATTR_CMN_FULLPATH, 0, 0, 0, 0};
    struct {
        uint32_t length;
        attrreference_t name;
        char text[PATH_MAX];
    } got;
    say("getattrlist", getattrlist(data, &list, &got, sizeof(got), 0) ? NULL : (char *)&got.name + got.name.attr_dataoffset);
    say("fgetattrlist", fgetattrlist(fd, &list, &got, sizeof(got), 0) ? NULL : (char *)&got.name + got.name.attr_dataoffset);
    close(fd);
}

static void the_bundles(NSString *app)
{
    NSBundle *game = [NSBundle bundleWithPath:app];
    if (game != [NSBundle mainBundle]) say("the main bundle again", NULL);
    say_name("bundlePath", [game bundlePath]);
    say_name("resourcePath", [game resourcePath]);
    say_name("executablePath", [game executablePath]);
    say_name("privateFrameworksPath", [game privateFrameworksPath]);
    say_name("builtInPlugInsPath", [game builtInPlugInsPath]);
    say_name("pathForResource", [game pathForResource:@"data" ofType:@"txt"]);
    say_name("pathsForResourcesOfType", [[game pathsForResourcesOfType:@"txt" inDirectory:nil] lastObject]);
    say_name("pathForAuxiliaryExecutable", [game pathForAuxiliaryExecutable:@"tool"]);
    say_url("bundleURL", [game bundleURL]);
    say_url("resourceURL", [game resourceURL]);
    say_url("URLForResource", [game URLForResource:@"data" withExtension:@"txt"]);
    say_name("bundleForClass", [[NSBundle bundleForClass:[InGame class]] bundlePath]);
    say_name("bundleForClass in a library", [[NSBundle bundleForClass:library_class()] bundlePath]);

    NSBundle *plugin = [NSBundle bundleWithPath:[app stringByAppendingPathComponent:@"Contents/PlugIns/Part.bundle"]];
    say_name("a plug-in", [plugin bundlePath]);
    say_name("  its executable", [plugin executablePath]);
    Class part = [plugin principalClass];
    say_name("  bundleForClass", part ? [[NSBundle bundleForClass:part] bundlePath] : nil);
    say("  class_getImageName", part ? class_getImageName(part) : NULL);

    CFURLRef url = CFURLCreateFromFileSystemRepresentation(NULL, (const UInt8 *)[app fileSystemRepresentation], (CFIndex)strlen([app fileSystemRepresentation]), true);
    CFBundleRef bundle = CFBundleCreate(NULL, url);
    if (bundle != CFBundleGetMainBundle()) say("the main CFBundle again", NULL);
    say_cf("CFBundleCopyBundleURL", CFBundleCopyBundleURL(bundle));
    say_cf("CFBundleCopyExecutableURL", CFBundleCopyExecutableURL(bundle));
    say_cf("CFBundleCopyResourcesDirectoryURL", CFBundleCopyResourcesDirectoryURL(bundle));
    say_cf("CFBundleCopyResourceURL", CFBundleCopyResourceURL(bundle, CFSTR("data"), CFSTR("txt"), NULL));
    FSRef ref;
    Boolean got = CFURLGetFSRef(url, &ref);
    say_ref("CFURLGetFSRef", !got, &ref);
    say_cf("CFURLCreateFromFSRef", got ? CFURLCreateFromFSRef(NULL, &ref) : NULL);
    CFStringRef hfs = CFURLCopyFileSystemPath(url, kCFURLHFSPathStyle);
    say_cf("the way back from an HFS path", CFURLCreateWithFileSystemPath(NULL, hfs, kCFURLHFSPathStyle, true));
    CFRelease(hfs);
    CFRelease(url);
}

static void the_names(NSString *app)
{
    NSString *data = [app stringByAppendingPathComponent:@"Contents/Resources/data.txt"];
    NSString *dots = [app stringByAppendingPathComponent:@"Contents/MacOS/../Resources/data.txt"];
    NSURL *url = [NSURL fileURLWithPath:data];
    if (![[NSString stringWithContentsOfFile:data encoding:NSUTF8StringEncoding error:NULL] isEqualToString:@"data"]) say("the file", NULL);
    say_name("stringByStandardizingPath", [dots stringByStandardizingPath]);
    say_name("stringByResolvingSymlinksInPath", [dots stringByResolvingSymlinksInPath]);
    if (!strstr([app fileSystemRepresentation], "/Apps/")) say_url("standardizedURL", [[NSURL fileURLWithPath:dots] standardizedURL]);
    say_url("URLByStandardizingPath", [[NSURL fileURLWithPath:dots] URLByStandardizingPath]);
    say_url("URLByResolvingSymlinksInPath", [[NSURL fileURLWithPath:dots] URLByResolvingSymlinksInPath]);
    say_url("fileReferenceURL", [url fileReferenceURL]);
    say_url("filePathURL", [[url fileReferenceURL] filePathURL]);
    NSURL *parent = nil;
    [url getResourceValue:&parent forKey:NSURLParentDirectoryURLKey error:NULL];
    say_url("NSURLParentDirectoryURLKey", parent);
    NSData *bookmark = [url bookmarkDataWithOptions:0 includingResourceValuesForKeys:nil relativeToURL:nil error:NULL];
    say_url("a bookmark", [NSURL URLByResolvingBookmarkData:bookmark options:0 relativeToURL:nil bookmarkDataIsStale:NULL error:NULL]);
    FSRef ref;
    AliasHandle alias = NULL;
    Boolean changed;
    OSStatus error = FSPathMakeRef((const UInt8 *)[data fileSystemRepresentation], &ref, NULL);
    if (!error) error = FSNewAlias(NULL, &ref, &alias);
    if (!error) error = FSResolveAlias(NULL, alias, &ref, &changed);
    say_ref("an alias", error, &ref);
}

static void start(const char *how, const char *program, char **environment)
{
    char *arguments[] = {(char *)program, (char *)shown, (char *)how, NULL};
    pid_t pid;
    int status;
    if (posix_spawn(&pid, program, NULL, NULL, arguments, environment) || waitpid(pid, &status, 0) != pid || status) say(how, NULL);
}

int main(int argc, char **argv)
{
    NSAutoreleasePool *pool = [NSAutoreleasePool new];
    setvbuf(stdout, NULL, _IOLBF, 0);
    if (argc < 3) return 1;
    shown = argv[1];
    the_program(argv);
    for (int k = 1; k < argc; ++k) {
        int before = wrong;
        the_folder(argv[k]);
        the_bundles(text(argv[k]));
        the_names(text(argv[k]));
        if (wrong != before) printf("  above: from %s\n", argv[k]);
    }

    char folder[PATH_MAX], line[2 * PATH_MAX], *nothing[] = {NULL};
    snprintf(folder, sizeof(folder), "%s/Contents/MacOS", shown);
    if (chdir(folder)) return 2;
    NSTask *task = [[NSTask new] autorelease];
    [task setLaunchPath:[text(shown) stringByAppendingPathComponent:@"Contents/MacOS/tool"]];
    [task setArguments:[NSArray arrayWithObjects:text(shown), @"NSTask", nil]];
    [task launch];
    [task waitUntilExit];
    start("a relative path", "./tool", environ);
    start("an empty environment", "./tool", nothing);
    snprintf(line, sizeof(line), "'%s/tool' '%s' system", folder, shown);
    if (system(line)) return 3;
    printf("%d of %d wrong\n", wrong, asked);
    [pool drain];
    return 0;
}
