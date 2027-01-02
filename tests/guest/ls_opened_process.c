// sdk: 10.6
// An application that this program opened is in the list of processes, with its name, its codes and
// its place, until it ends. Documents that an Apple event asks it to open reach Launch Services.
// Headless an application of the host is only noted, so the second part reads what the log says.
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
#include <Carbon/Carbon.h>
#include <fcntl.h>
#include <mach-o/dyld.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static char base[1024];

static void copy(const char *from, const char *to)
{
    FILE *a = fopen(from, "rb"), *b = fopen(to, "wb");
    char buffer[4096];
    size_t n;
    while (a && b && (n = fread(buffer, 1, sizeof(buffer), a)) > 0) fwrite(buffer, 1, n, b);
    if (a) fclose(a);
    if (b) fclose(b);
    chmod(to, 0755);
}

static FSRef make_app(const char *name, const char *code, const char *program)
{
    char path[1200];
    FSRef app;
    snprintf(path, sizeof(path), "%s/%s.app", base, name);
    mkdir(path, 0755);
    snprintf(path, sizeof(path), "%s/%s.app/Contents", base, name);
    mkdir(path, 0755);
    snprintf(path, sizeof(path), "%s/%s.app/Contents/MacOS", base, name);
    mkdir(path, 0755);
    snprintf(path, sizeof(path), "%s/%s.app/Contents/MacOS/%s", base, name, name);
    copy(program, path);
    snprintf(path, sizeof(path), "%s/%s.app/Contents/Info.plist", base, name);
    FILE *f = fopen(path, "w");
    fprintf(f,
            "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<plist version=\"1.0\"><dict><key>CFBundleExecutable</key>"
            "<string>%s</string><key>CFBundleIdentifier</key><string>org.example.s32%s</string>"
            "<key>CFBundlePackageType</key><string>APPL</string><key>CFBundleSignature</key><string>%s</string>"
            "<key>LSBackgroundOnly</key><true/></dict></plist>\n",
            name, name, code);
    fclose(f);
    snprintf(path, sizeof(path), "%s/%s.app", base, name);
    FSPathMakeRef((const UInt8 *)path, &app, NULL);
    return app;
}

static int find(const FSRef *app, ProcessSerialNumber *found)
{
    ProcessSerialNumber psn = {0, kNoProcess};
    int times = 0;
    for (int k = 0; k < 1000 && GetNextProcess(&psn) == noErr; ++k) {
        FSRef place;
        if (GetProcessBundleLocation(&psn, &place) || FSCompareFSRefs(&place, app)) continue;
        ++times;
        *found = psn;
    }
    return times;
}

static void code(const char *label, OSType type)
{
    printf(", %s %c%c%c%c", label, (int)(type >> 24), (int)(type >> 16 & 255), (int)(type >> 8 & 255), (int)(type & 255));
}

static void describe(ProcessSerialNumber *psn)
{
    ProcessInfoRec info;
    Str255 title = "";
    FSSpec spec;
    FSRef file;
    HFSUniStr255 name;
    CFStringRef text = NULL;
    char plain[256] = "";
    Boolean same = false;
    memset(&info, 0, sizeof(info));
    info.processInfoLength = sizeof(info);
    info.processName = title;
    info.processAppSpec = &spec;
    printf("information %d: %.*s", GetProcessInformation(psn, &info), title[0], title + 1);
    code("type", info.processType);
    code("signature", info.processSignature);
    SameProcess(&info.processNumber, psn, &same);
    printf(", its number %d, opened by this program %d", same, info.processLauncher.lowLongOfPSN == kCurrentProcess);
    memset(&name, 0, sizeof(name));
    if (!FSpMakeFSRef(&spec, &file)) FSGetCatalogInfo(&file, kFSCatInfoNone, NULL, &name, NULL, NULL);
    printf(", file name of %d letters\n", name.length);
    int err = CopyProcessName(psn, &text);
    if (text) CFStringGetCString(text, plain, sizeof(plain), kCFStringEncodingUTF8);
    printf("name %d %s, to the front %d\n", err, plain, SetFrontProcess(psn));
}

static int send_documents(const ProcessSerialNumber *psn, const char **names, int count)
{
    AEDesc target = {typeNull, NULL}, list = {typeNull, NULL};
    AppleEvent event = {typeNull, NULL};
    AECreateDesc(typeProcessSerialNumber, psn, sizeof(*psn), &target);
    AECreateList(NULL, 0, false, &list);
    for (int k = 0; k < count; ++k) {
        char path[1200];
        FSRef ref;
        AliasHandle alias = NULL;
        snprintf(path, sizeof(path), "%s/%s", base, names[k]);
        close(open(path, O_CREAT | O_WRONLY, 0644));
        FSPathMakeRef((const UInt8 *)path, &ref, NULL);
        if (k) {
            AEPutPtr(&list, 0, typeFSRef, &ref, sizeof(ref));
            continue;
        }
        FSNewAlias(NULL, &ref, &alias);
        HLock((Handle)alias);
        AEPutPtr(&list, 0, typeAlias, *alias, GetHandleSize((Handle)alias));
        DisposeHandle((Handle)alias);
    }
    AECreateAppleEvent(kCoreEventClass, kAEOpenDocuments, &target, kAutoGenerateReturnID, kAnyTransactionID, &event);
    AEPutParamDesc(&event, keyDirectObject, &list);
    int err = AESend(&event, NULL, kAENoReply | kAENeverInteract, kAENormalPriority, kAEDefaultTimeout, NULL, NULL);
    AEDisposeDesc(&event);
    AEDisposeDesc(&list);
    AEDisposeDesc(&target);
    return err;
}

/* what the log says about Viewer.app, without the folders */
static void show_log(const char *path)
{
    FILE *f = fopen(path, "r");
    char line[8192];
    while (f && fgets(line, sizeof(line), f)) {
        char *at = strstr(line, "Viewer.app with "), *folder;
        if (!at) continue;
        size_t length = strlen(base);
        while ((folder = strstr(at, base))) memmove(folder, folder + length + 1, strlen(folder + length + 1) + 1);
        while ((folder = strstr(at, "file:///private"))) memmove(folder + 7, folder + 15, strlen(folder + 15) + 1);
        while ((folder = strstr(at, "file://"))) {
            char *last = folder, *end = folder + strcspn(folder, " \n");
            for (char *p = folder; p < end; ++p)
                if (*p == '/') last = p + 1;
            memmove(folder, last, strlen(last) + 1);
        }
        printf("log: %s", at);
    }
    if (f) fclose(f);
}

int main(void)
{
    char self[1200], log[1200];
    uint32_t size = sizeof(self);
    _NSGetExecutablePath(self, &size);
    if (strstr(self, "/Helper.app/")) return sleep(60);
    setvbuf(stdout, NULL, _IOLBF, 0);
    realpath(getenv("TMPDIR") ? getenv("TMPDIR") : "/tmp", base);
    snprintf(log, sizeof(log), "%s/log.txt", base);

    FSRef helper = make_app("Helper", "HELP", self), viewer = make_app("Viewer", "VIEW", "/usr/bin/true");
    ProcessSerialNumber psn = {0, 0}, found = {0, 0};
    LSApplicationParameters p;
    memset(&p, 0, sizeof(p));
    p.application = &helper;
    p.flags = kLSLaunchDefaults;
    printf("before %d\n", find(&helper, &found));
    printf("open %d", (int)LSOpenApplication(&p, &psn));
    printf(", found %d", find(&helper, &found));
    Boolean same = false;
    SameProcess(&psn, &found, &same);
    printf(", the same %d\n", same);
    describe(&found);
    pid_t pid = 0;
    ProcessSerialNumber back = {5, 5};
    GetProcessPID(&found, &pid);
    printf("for its pid %d", (int)GetProcessForPID(pid, &back));
    SameProcess(&back, &found, &same);
    printf(" %d\n", same);
    KillProcess(&found);
    int left = 1;
    for (int k = 0; k < 300 && left; ++k) {
        usleep(10000);
        left = find(&helper, &back);
    }
    printf("ended: found %d, information %d, to the front %d\n", left, GetProcessInformation(&found, &(ProcessInfoRec){sizeof(ProcessInfoRec)}),
           SetFrontProcess(&found));

    int errors = dup(2), file = open(log, O_CREAT | O_TRUNC | O_WRONLY, 0644);
    dup2(file, 2);
    LSLaunchFSRefSpec refs;
    memset(&refs, 0, sizeof(refs));
    refs.appRef = &viewer;
    refs.launchFlags = kLSLaunchNoParams;
    int before = find(&viewer, &found), err = LSOpenFromRefSpec(&refs, NULL);
    printf("viewer before %d, open %d, found %d\n", before, err, find(&viewer, &found));
    describe(&found);
    const char *names[] = {"movie.swf", "second.swf"};
    err = send_documents(&found, names, 1);
    printf("one document %d\n", err);
    err = send_documents(&found, names, 2);
    printf("two documents %d\n", err);
    err = LSOpenFromRefSpec(&refs, NULL);
    fflush(stderr);
    dup2(errors, 2);
    show_log(log);
    return 0;
}
