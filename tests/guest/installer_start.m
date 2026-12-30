// sdk: 10.6
// framework: Cocoa
// What the start program of a large installer does before its first window: asks for the system, the free space and its place,
// starts Apple's tools, reads what they write, and starts its next program.
#import <Cocoa/Cocoa.h>
#include <stdio.h>
#include <sys/mount.h>
#include <sys/sysctl.h>
#include <mach-o/dyld.h>

static NSString *output(NSString *tool, NSArray *arguments, int *status)
{
    NSTask *task = [[[NSTask alloc] init] autorelease];
    NSPipe *pipe = [NSPipe pipe];
    [task setLaunchPath:tool];
    [task setArguments:arguments];
    [task setStandardOutput:pipe];
    [task setStandardError:pipe];
    [task launch];
    NSData *data = [[pipe fileHandleForReading] readDataToEndOfFile];
    [task waitUntilExit];
    *status = [task terminationStatus];
    return [[[NSString alloc] initWithData:data encoding:NSUTF8StringEncoding] autorelease];
}

int main(int argc, char **argv)
{
    NSAutoreleasePool *pool = [NSAutoreleasePool new];
    if (argc > 1) {
        printf("the next program was started with %s\n", argv[1]);
        return 7;
    }
    SInt32 major = 0, minor = 0, architecture = 0;
    Gestalt(gestaltSystemVersionMajor, &major);
    Gestalt(gestaltSystemVersionMinor, &minor);
    Gestalt(gestaltSysArchitecture, &architecture);
    NSDictionary *system = [NSDictionary dictionaryWithContentsOfFile:@"/System/Library/CoreServices/SystemVersion.plist"];
    NSArray *parts = [[system objectForKey:@"ProductVersion"] componentsSeparatedByString:@"."];
    printf("10.6 or later %d, the file says the same %d, Intel %d\n", major == 10 && minor >= 6,
           [[parts objectAtIndex:0] intValue] == major && [[parts objectAtIndex:1] intValue] == minor, architecture == gestaltIntel);
    int cores = 0;
    unsigned long long memory = 0;
    size_t size = sizeof(cores);
    int first = sysctlbyname("hw.logicalcpu", &cores, &size, NULL, 0);
    size = sizeof(memory);
    int second = sysctlbyname("hw.memsize", &memory, &size, NULL, 0);
    printf("processors %d, a gigabyte of memory or more %d\n", !first && cores > 0, !second && memory >> 30 > 0);

    struct statfs disk;
    int failed = statfs("/", &disk);
    double space = (double)disk.f_bavail * disk.f_bsize;
    NSDictionary *about = [[NSFileManager defaultManager] attributesOfFileSystemForPath:@"/" error:NULL];
    double other = [[about objectForKey:NSFileSystemFreeSize] doubleValue];
    FSRef root;
    FSCatalogInfo catalog;
    FSVolumeInfo volume;
    FSPathMakeRef((const UInt8 *)"/", &root, NULL);
    FSGetCatalogInfo(&root, kFSCatInfoVolume, &catalog, NULL, NULL, NULL);
    OSStatus asked = FSGetVolumeInfo(catalog.volume, 0, NULL, kFSVolInfoSizes, &volume, NULL, NULL);
    printf("free space %d, Foundation agrees %d, Carbon agrees %d\n", !failed && space > 1e8, other > space / 2 && other < space * 2,
           asked == noErr && (double)volume.freeBytes > space / 2);

    int status = -1;
    NSString *text = output(@"/usr/bin/hdiutil", [NSArray arrayWithObject:@"help"], &status);
    printf("hdiutil: status %d, lists its verbs %d\n", status, [text rangeOfString:@"imageinfo"].length > 0);
    text = output(@"/bin/sh", [NSArray arrayWithObjects:@"-c", @"echo out; echo wrong >&2; exit 3", nil], &status);
    printf("sh: status %d, \"%s\"\n", status, [[text stringByReplacingOccurrencesOfString:@"\n" withString:@" "] UTF8String]);
    char line[200] = "", path[2048];
    FILE *f = popen("/usr/bin/plutil -extract ProductName raw /System/Library/CoreServices/SystemVersion.plist", "r");
    if (f) fgets(line, sizeof(line), f);
    printf("popen: status %d, %s\n", f ? pclose(f) : -1, strstr(line, "mac") || strstr(line, "Mac") ? "named" : "nothing");
    unsigned length = sizeof(path);
    _NSGetExecutablePath(path, &length);
    text = output([NSString stringWithUTF8String:path], [NSArray arrayWithObject:@"--from=installer"], &status);
    printf("%sstatus %d\n", [text UTF8String], status);
    [pool drain];
    return 0;
}
