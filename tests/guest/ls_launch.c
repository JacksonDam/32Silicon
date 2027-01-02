// sdk: 10.6
// Every way to launch an application starts it, with its folder at /, a process serial number
// argument and the given arguments and environment. The program launches a copy of itself in a
// bundle of its own.
#include <Carbon/Carbon.h>
#include <mach-o/dyld.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static char base[1024], bundle[1100], program[1200], note[1200];

static void copy(const char *from, const char *to)
{
    FILE *a = fopen(from, "rb"), *b = fopen(to, "wb");
    char buffer[4096];
    size_t n;
    while (a && b && (n = fread(buffer, 1, sizeof(buffer), a)) > 0)
        fwrite(buffer, 1, n, b);
    if (a)
        fclose(a);
    if (b)
        fclose(b);
    chmod(to, 0755);
}

static int child(int argc, char **argv)
{
    char path[1200], cwd[1024] = "?";
    uint32_t size = sizeof(path);
    _NSGetExecutablePath(path, &size);
    char *end = strstr(path, "/Child.app");
    if (!end)
        return 0;
    strcpy(end, "/note.txt.new");
    FILE *f = fopen(path, "w");
    getcwd(cwd, sizeof(cwd));
    const char *value = getenv("S32_LAUNCH_VALUE");
    int stays = value && !strcmp(value, "stay");
    fprintf(f, "cwd %s value %s args", cwd, value ? value : "none");
    for (int k = 1; k < argc; ++k)
        fprintf(f, " %s", strncmp(argv[k], "-psn_", 5) ? argv[k] : "-psn");
    fclose(f);
    char final[1200];
    strcpy(final, path);
    final[strlen(final) - 4] = 0;
    rename(path, final);
    if (stays)
        sleep(60);
    return 0;
}

static void wait_note(const char *label, int err)
{
    char line[1024] = "nothing ran";
    for (int k = 0; k < 100 && !err && access(note, F_OK); ++k)
        usleep(50000);
    FILE *f = fopen(note, "r");
    if (f) {
        fgets(line, sizeof(line), f);
        fclose(f);
        unlink(note);
    }
    printf("%s %d: %s\n", label, err, line);
    usleep(300000);
}

int main(int argc, char **argv)
{
    char self[1200];
    uint32_t size = sizeof(self);
    _NSGetExecutablePath(self, &size);
    if (strstr(self, "/Child.app/"))
        return child(argc, argv);
    setvbuf(stdout, NULL, _IOLBF, 0);
    realpath(getenv("TMPDIR") ? getenv("TMPDIR") : "/tmp", base);
    snprintf(bundle, sizeof(bundle), "%s/Child.app", base);
    snprintf(note, sizeof(note), "%s/note.txt", base);
    mkdir(bundle, 0755);
    snprintf(program, sizeof(program), "%s/Contents", bundle);
    mkdir(program, 0755);
    snprintf(program, sizeof(program), "%s/Contents/Info.plist", bundle);
    FILE *f = fopen(program, "w");
    fputs("<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<plist "
          "version=\"1.0\"><dict><key>CFBundleExecutable</key><string>Child</string>"
          "<key>CFBundleIdentifier</key><string>org.example.s32child</string><key>CFBundlePackageType</"
          "key><string>APPL</string>"
          "<key>LSBackgroundOnly</key><true/></dict></plist>\n",
          f);
    fclose(f);
    snprintf(program, sizeof(program), "%s/Contents/MacOS", bundle);
    mkdir(program, 0755);
    snprintf(program, sizeof(program), "%s/Contents/MacOS/Child", bundle);
    copy(self, program);
    unlink(note);

    FSRef app, file;
    FSPathMakeRef((const UInt8 *)bundle, &app, NULL);
    FSPathMakeRef((const UInt8 *)program, &file, NULL);
    CFURLRef url = CFURLCreateFromFSRef(NULL, &app), launched = NULL;
    FSRef out;
    memset(&out, 0, sizeof(out));
    int err = LSOpenFSRef(&app, &out);
    wait_note("LSOpenFSRef", err);
    printf("same ref %d\n", FSCompareFSRefs(&app, &out));
    err = LSOpenCFURLRef(url, &launched);
    wait_note("LSOpenCFURLRef", err);
    printf("same url %d\n", launched && CFEqual(CFURLCopyFileSystemPath(url, 0), CFURLCopyFileSystemPath(launched, 0)));

    const void *words[] = {CFSTR("one"), CFSTR("two words")};
    const void *key = CFSTR("S32_LAUNCH_VALUE"), *value = CFSTR("set");
    LSApplicationParameters p;
    memset(&p, 0, sizeof(p));
    p.application = &app;
    p.flags = kLSLaunchDefaults;
    p.argv = CFArrayCreate(NULL, words, 2, &kCFTypeArrayCallBacks);
    p.environment =
        CFDictionaryCreate(NULL, &key, &value, 1, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    ProcessSerialNumber psn = {0, 0};
    err = LSOpenApplication(&p, &psn);
    wait_note("LSOpenApplication", err);
    printf("serial number %d\n", psn.lowLongOfPSN != 0);
    p.argv = CFArrayCreate(NULL, words, 2, NULL);
    p.environment = CFDictionaryCreate(NULL, &key, &value, 1, NULL, NULL);
    err = LSOpenApplication(&p, &psn);
    wait_note("LSOpenApplication, plain containers", err);

    value = CFSTR("stay");
    p.environment =
        CFDictionaryCreate(NULL, &key, &value, 1, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    err = LSOpenApplication(&p, &psn);
    wait_note("LSOpenApplication of one that stays", err);
    pid_t pid = 0;
    err = GetProcessPID(&psn, &pid);
    printf("its process %d: %d\n", err, pid > 0 && pid != getpid() && !kill(pid, 0));
    printf("KillProcess %d\n", KillProcess(&psn));
    int gone = 0;
    for (int k = 0; k < 200 && !gone; ++k) {
        usleep(10000);
        gone = pid > 0 && kill(pid, 0) != 0;
    }
    printf("gone %d, again %d\n", gone, KillProcess(&psn));

    p.argv = NULL;
    p.environment = NULL;
    p.application = &file;
    err = LSOpenApplication(&p, &psn);
    wait_note("LSOpenApplication of the program", err);

    LSLaunchFSRefSpec refs;
    memset(&refs, 0, sizeof(refs));
    refs.appRef = &app;
    refs.launchFlags = kLSLaunchDefaults;
    err = LSOpenFromRefSpec(&refs, NULL);
    wait_note("LSOpenFromRefSpec", err);
    refs.appRef = NULL;
    refs.itemRefs = &app;
    refs.numDocs = 1;
    err = LSOpenFromRefSpec(&refs, NULL);
    wait_note("LSOpenFromRefSpec item", err);
    LSLaunchURLSpec urls = {url, NULL, NULL, kLSLaunchDefaults, NULL};
    err = LSOpenFromURLSpec(&urls, NULL);
    wait_note("LSOpenFromURLSpec", err);

    FSSpec spec;
    LaunchParamBlockRec pb;
    memset(&pb, 0, sizeof(pb));
    pb.launchBlockID = extendedBlock;
    pb.launchEPBLength = extendedBlockLen;
    pb.launchControlFlags = launchContinue | launchNoFileFlags;
    pb.launchAppSpec = &spec;
    FSGetCatalogInfo(&app, kFSCatInfoNone, NULL, NULL, &spec, NULL);
    err = LaunchApplication(&pb);
    wait_note("LaunchApplication", err);
    printf("serial number %d\n", pb.launchProcessSN.lowLongOfPSN != 0);
    FSGetCatalogInfo(&file, kFSCatInfoNone, NULL, NULL, &spec, NULL);
    err = LaunchApplication(&pb);
    wait_note("LaunchApplication of the program", err);
    unlink(program);
    err = LSOpenFSRef(&app, NULL);
    wait_note("no program", err);
    return 0;
}
