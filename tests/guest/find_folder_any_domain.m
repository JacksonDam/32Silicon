// sdk: 10.6
/* A program that names no domain asks for the Application Support folder of all users. It has to find there what an installer
   left in it, and all it makes there itself, with every call. */
#import <Cocoa/Cocoa.h>
#include <AudioToolbox/AudioToolbox.h>
#include <Carbon/Carbon.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <glob.h>
#include <spawn.h>
#include <stdio.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#define NAME "32Silicon any domain"
#define INSTALLED "/Library/Application Support/" NAME

static char base[1024], folder[1024];

static const char *in(const char *directory, const char *name)
{
    static char paths[8][1200];
    static int k;
    char *p = paths[k++ & 7];
    snprintf(p, sizeof(paths[0]), "%s/%s", directory, name);
    return p;
}

static const char *at(const char *name) { return in(folder, name); }
static NSString *ns(const char *name) { return [NSString stringWithUTF8String:at(name)]; }

static CFURLRef url(const char *name)
{
    const char *p = at(name);
    return CFURLCreateFromFileSystemRepresentation(NULL, (const UInt8 *)p, strlen(p), 0);
}

static int there(const char *path)
{
    struct stat st;
    return stat(path, &st) == 0;
}

static int put(const char *path, const char *text)
{
    FILE *f = fopen(path, "w");
    return f && fputs(text, f) >= 0 && fclose(f) == 0;
}

static const char *get(const char *path)
{
    static char text[2][64];
    static int k;
    char *t = text[k++ & 1];
    FILE *f = fopen(path, "r");
    *t = 0;
    if (!f) return "nothing";
    fgets(t, sizeof(text[0]), f);
    fclose(f);
    return t;
}

static UniCharCount uni(const char *s, UniChar *out)
{
    UniCharCount n = 0;
    for (; s[n]; ++n) out[n] = (UniChar)(unsigned char)s[n];
    return n;
}

static void list(const char *when)
{
    printf("%s:", when);
    DIR *d = opendir(folder);
    for (struct dirent *e; d && (e = readdir(d));)
        if (e->d_name[0] != '.') printf(" %s", e->d_name);
    if (d) closedir(d);

    FSRef ref, items[4];
    FSIterator it;
    ItemCount got = 0, all = 0;
    FSCatalogInfo info;
    FSPathMakeRef((const UInt8 *)folder, &ref, NULL);
    FSOpenIterator(&ref, kFSIterateFlat, &it);
    for (OSErr err = 0; !err; all += got) got = 0, err = FSGetCatalogInfoBulk(it, 4, &got, NULL, kFSCatInfoNone, NULL, items, NULL, NULL);
    FSCloseIterator(it);
    FSGetCatalogInfo(&ref, kFSCatInfoNodeID | kFSCatInfoValence, &info, NULL, NULL, NULL);
    printf("; iterator %d, valence %d", (int)all, (int)info.valence);

    FSSpec spec;
    CInfoPBRec pb;
    Str255 name;
    short index = 0;
    FSGetCatalogInfo(&ref, kFSCatInfoNone, NULL, NULL, &spec, NULL);
    do {
        memset(&pb, 0, sizeof(pb));
        pb.dirInfo.ioNamePtr = name;
        pb.dirInfo.ioVRefNum = spec.vRefNum;
        pb.dirInfo.ioDrDirID = info.nodeID;
        pb.dirInfo.ioFDirIndex = ++index;
    } while (!PBGetCatInfoSync(&pb));
    NSFileManager *files = [NSFileManager defaultManager];
    NSString *path = [NSString stringWithUTF8String:folder];
    printf(", index %d", index - 1);
    printf(", paths %d", (int)[[files contentsOfDirectoryAtPath:path error:NULL] count]);
    printf(", URLs %d", (int)[[files contentsOfDirectoryAtURL:[NSURL fileURLWithPath:path] includingPropertiesForKeys:nil options:0 error:NULL] count]);
    printf(", below %d\n", (int)[[[files enumeratorAtPath:path] allObjects] count]);
}

static void installer(void)
{
    mkdir(INSTALLED, 0755);
    mkdir(INSTALLED "/parts", 0755);
    put(INSTALLED "/data.txt", "installed");
    put(INSTALLED "/parts/more.txt", "installed too");
}

static void found(void)
{
    FSRef ref, all, by_path;
    UniChar name[64];
    SInt16 volume;
    SInt32 directory;
    FSSpec spec;
    FSFindFolder(kOnSystemDisk, kApplicationSupportFolderType, kDontCreateFolder, &all);
    OSErr child = FSMakeFSRefUnicode(&all, uni(NAME, name), name, kTextEncodingUnknown, &ref);
    if (!child) child = FSMakeFSRefUnicode(&ref, uni("parts", name), name, kTextEncodingUnknown, &ref);
    if (!child) child = FSMakeFSRefUnicode(&ref, uni("more.txt", name), name, kTextEncodingUnknown, &ref);
    OSStatus path = FSPathMakeRef((const UInt8 *)at("parts/more.txt"), &by_path, NULL);
    FindFolder(kOnSystemDisk, kApplicationSupportFolderType, kDontCreateFolder, &volume, &directory);
    OSErr old = FSMakeFSSpec(volume, directory, (const UInt8 *)"\036:" NAME ":data.txt", &spec);
    printf("found: read \"%s\" \"%s\"", get(at("data.txt")), get(at("parts/more.txt")));
    printf(", child %d, path %d, the same %d, spec %d", child, (int)path, FSCompareFSRefs(&ref, &by_path) == noErr, old);
    printf(", Cocoa \"%s\"\n", [[NSString stringWithContentsOfFile:ns("data.txt") encoding:NSUTF8StringEncoding error:NULL] UTF8String]);
}

static void make(void)
{
    char *target = NULL, *arguments[] = {(char *)at("run.sh"), NULL}, *environment[] = {NULL};
    printf("made: folder there %d, save %d", mkdir(folder, 0755) == -1 && errno == EEXIST, put(at("save.txt"), "saved"));
    printf(", copy %d", (int)FSPathCopyObjectSync(at("save.txt"), at("parts"), CFSTR("copy.txt"), &target, 0));
    printf(" \"%s\"", get(at("parts/copy.txt")));

    pid_t child = 0;
    int status = -1;
    put(at("run.sh"), "#!/bin/sh\nexit 7\n");
    chmod(at("run.sh"), 0755);
    if (!posix_spawn(&child, at("run.sh"), NULL, NULL, arguments, environment)) waitpid(child, &status, 0);
    printf(", program %d", WIFEXITED(status) ? WEXITSTATUS(status) : -1);

    NSDictionary *plist = [NSDictionary dictionaryWithObject:@"any.domain" forKey:@"CFBundleIdentifier"];
    [[NSFileManager defaultManager] createDirectoryAtPath:ns("Plug.bundle/Contents") withIntermediateDirectories:YES attributes:nil error:NULL];
    [plist writeToFile:ns("Plug.bundle/Contents/Info.plist") atomically:YES];
    CFBundleRef bundle = CFBundleCreate(NULL, url("Plug.bundle"));
    printf(", bundles %d %d", bundle && CFBundleGetIdentifier(bundle), [[[NSBundle bundleWithPath:ns("Plug.bundle")] bundleIdentifier] length] == 10);

    AudioStreamBasicDescription format = {44100, kAudioFormatLinearPCM, kAudioFormatFlagIsSignedInteger | kAudioFormatFlagIsPacked, 2, 1, 2, 1, 16, 0};
    AudioFileID sound = NULL;
    OSStatus err = AudioFileCreateWithURL(url("sound.wav"), kAudioFileWAVEType, &format, kAudioFileFlags_EraseFile, &sound);
    if (sound) AudioFileClose(sound);
    printf(", sound %d %d", (int)err, there(at("sound.wav")));

    struct statfs volume;
    glob_t names;
    err = glob(at("s*"), 0, NULL, &names);
    printf(", statfs %d, glob %d %d\n", statfs(at("save.txt"), &volume), (int)err, (int)names.gl_pathc);
}

/* a name that belongs to somebody else and is only root's to change */
static void taken(void)
{
    const char *apple = in(base, "Apple"), *save = in(apple, "32Silicon save.txt");
    int fresh = mkdir(apple, 0755);
    printf("taken name: there %d", (!fresh || errno == EEXIST) && there(apple));
    printf(", saved %d", put(save, "saved"));
    printf(" \"%s\"", get(save));
    printf(", removed %d %d\n", unlink(save), there(save));
}

int main(void)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    FSRef ref;
    printf("folder %d", FSFindFolder(kOnSystemDisk, kApplicationSupportFolderType, kCreateFolder, &ref));
    printf(" %d\n", (int)FSRefMakePath(&ref, (UInt8 *)base, sizeof(base)));
    snprintf(folder, sizeof(folder), "%s/%s", base, NAME);
    printf("not installed: %d %d\n", there(folder), there(at("data.txt")));
    installer();
    found();
    list("installed");
    make();
    list("with its files");
    [[NSFileManager defaultManager] removeItemAtPath:[NSString stringWithUTF8String:folder] error:NULL];
    [[NSFileManager defaultManager] removeItemAtPath:@INSTALLED error:NULL];
    printf("removed: %d\n", there(folder));
    printf("new: %d", mkdir(folder, 0755));
    printf(" %d, there %d, removed %d\n", put(at("save.txt"), "saved"), there(at("save.txt")), unlink(at("save.txt")) || rmdir(folder));
    taken();
    [pool release];
    return 0;
}
