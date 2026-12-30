// sdk: 10.6
// framework: Carbon
/* Wolfenstein: Enemy Territory looks for its files by paths such as "Games:Wolfenstein ET:etmain" */
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
#include <Carbon/Carbon.h>
#include <stdio.h>
#include <string.h>
#include <sys/mount.h>

static int hfs_path(const char *path, Str255 out)
{
    char text[256];
    CFURLRef url = CFURLCreateFromFileSystemRepresentation(NULL, (const UInt8 *)path, strlen(path), true);
    CFStringRef s = CFURLCopyFileSystemPath(url, kCFURLHFSPathStyle);
    int ok = s && CFStringGetCString(s, text, sizeof(text), kCFStringEncodingMacRoman) && CFStringGetPascalString(s, out, 256, kCFStringEncodingMacRoman);
    if (s) CFRelease(s);
    CFRelease(url);
    return ok;
}

int main(void)
{
    struct statfs *mounted;
    int count = getmntinfo(&mounted, MNT_NOWAIT), wrong = 0, startup = 0;
    for (int k = 0; k < count; ++k) {
        const char *path = mounted[k].f_mntonname;
        FSSpec spec;
        FSRef ref;
        Str255 name;
        char found[1024] = "";
        if (strcmp(path, "/") && strncmp(path, "/Volumes/", 9)) continue;
        if (!hfs_path(path, name)) continue;
        if (name[name[0]] != ':') name[++name[0]] = ':';
        OSErr made = FSMakeFSSpec(0, 0, name, &spec);
        if (!made && !FSpMakeFSRef(&spec, &ref)) FSRefMakePath(&ref, (UInt8 *)found, sizeof(found));
        CInfoPBRec info;
        memset(&info, 0, sizeof(info));
        info.dirInfo.ioNamePtr = name;
        OSErr got = PBGetCatInfoSync(&info);
        if (made || got || !(info.hFileInfo.ioFlAttrib & kioFlAttribDirMask) || strcmp(found, path)) ++wrong;
        startup += !strcmp(path, "/");
    }
    printf("volumes: startup %d, wrong %d\n", startup, wrong);
    FSSpec spec;
    printf("no such volume %d\n", FSMakeFSSpec(0, 0, "\pNo Such Disk 32:File", &spec));
    return 0;
}
