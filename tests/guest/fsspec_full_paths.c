// sdk: 10.6
/* A full pathname names its volume itself, so the volume number and the folder beside it do not count (Inside Macintosh: Files,
   "Names and Pathnames"). */
#include <Carbon/Carbon.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void to_pascal(Str255 out, const char *a, const char *b)
{
    snprintf((char *)out + 1, 255, "%s%s", a, b);
    out[0] = (unsigned char)strlen((char *)out + 1);
}

int main(void)
{
    const SInt16 volumes[] = {0, -77, -32000};
    FSRef folder;
    FSSpec spec;
    Str255 path, partial, here;
    const char *tmp = getenv("TMPDIR");
    char file[1024];
    snprintf(file, sizeof(file), "%s/spec.txt", tmp ? tmp : "/tmp");
    FILE *f = fopen(file, "w");
    if (!f) return 1;
    fputs("text", f);
    fclose(f);
    CFURLRef url = CFURLCreateFromFileSystemRepresentation(NULL, (const UInt8 *)tmp, (CFIndex)strlen(tmp), true);
    CFStringRef hfs = url && CFURLGetFSRef(url, &folder) ? CFURLCopyFileSystemPath(url, kCFURLHFSPathStyle) : NULL;
    char text[256];
    if (!hfs || !CFStringGetCString(hfs, text, 200, kCFStringEncodingMacRoman)) return 1;
    to_pascal(path, text, ":spec.txt");
    to_pascal(partial, ":", "spec.txt");
    for (int k = 0; k < 3; ++k) {
        SInt16 volume = volumes[k];
        printf("volume %d\n", volume);
        OSErr err = FSMakeFSSpec(volume, 9999999, path, &spec);
        printf("  FSMakeFSSpec %d %.*s\n", err, err ? 0 : spec.name[0], (char *)spec.name + 1);
        HParamBlockRec pb;
        memset(&pb, 0, sizeof(pb));
        pb.fileParam.ioNamePtr = path;
        pb.fileParam.ioVRefNum = volume;
        pb.fileParam.ioDirID = 9999999;
        err = PBHGetFInfoSync(&pb);
        printf("  PBHGetFInfo %d, %d bytes\n", err, err ? 0 : (int)pb.fileParam.ioFlLgLen);
        CInfoPBRec info;
        memset(&info, 0, sizeof(info));
        memcpy(here, path, 256);
        info.hFileInfo.ioNamePtr = here;
        info.hFileInfo.ioVRefNum = volume;
        err = PBGetCatInfoSync(&info);
        printf("  PBGetCatInfo %d, %d bytes\n", err, err ? 0 : (int)info.hFileInfo.ioFlLgLen);
        SInt16 file_ref = 0;
        err = HOpen(volume, 0, path, fsRdPerm, &file_ref);
        printf("  HOpen %d\n", err);
        if (!err) FSClose(file_ref);
        if (volume) printf("  a partial name %d\n", FSMakeFSSpec(volume, 0, partial, &spec));
    }
    to_pascal(path, "No such volume:", "spec.txt");
    printf("another volume %d\n", FSMakeFSSpec(0, 0, path, &spec));
    remove(file);
    return 0;
}
