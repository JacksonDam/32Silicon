// sdk: 10.6
#include <ApplicationServices/ApplicationServices.h>
#include <CoreServices/CoreServices.h>
#include <stdio.h>
#include <sys/stat.h>

static void look(const char *path)
{
    struct stat st;
    FSRef ref, item;
    CFStringRef name = CFStringCreateWithCString(NULL, path, kCFStringEncodingUTF8);
    CFURLRef url = CFURLCreateWithFileSystemPath(NULL, name, kCFURLPOSIXPathStyle, 0);
    LSItemInfoRecord info = {0};
    int found = CFURLGetFSRef(url, &ref), same = FSPathMakeRef((const UInt8 *)path, &item, NULL) == noErr;
    OSStatus err = found ? LSCopyItemInfoForRef(&ref, kLSRequestTypeCreator | kLSRequestBasicFlagsOnly, &info) : 0;
    printf("%s: stat %d, FSRef %d, path %d, program %d\n", path, stat(path, &st) == 0, found, same,
           found && err == noErr && (info.flags & kLSItemInfoIsApplication) != 0);
    CFRelease(url);
    CFRelease(name);
}

int main(void)
{
    look("/Applications/System Preferences.app");
    look("/Applications/TextEdit.app");
    look("/Applications/TextEdit.app/Contents/Info.plist");
    look("/Applications/Utilities/Terminal.app");
    look("/Applications/System Preferences");
    look("/Applications/No Such Program.app");
    return 0;
}
