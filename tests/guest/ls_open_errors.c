// sdk: 10.6
// Launch Services refuses to open what is missing, has no application or is no application, and
// leaves the caller's outputs alone.
#include <Carbon/Carbon.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
static char base[1024];

static CFURLRef file(const char *n, int dir)
{
    char p[1100];
    snprintf(p, 1100, "%s/%s", base, n);
    return CFURLCreateFromFileSystemRepresentation(NULL, (UInt8 *)p, strlen(p), dir);
}

static void make(const char *n)
{
    char p[1100];
    snprintf(p, 1100, "%s/%s", base, n);
    FILE *f = fopen(p, "w");
    if (f) {
        fputs("x", f);
        fclose(f);
    }
}

static void op(const char *n, CFURLRef u)
{
    CFURLRef l = (CFURLRef)0x5;
    int e = LSOpenCFURLRef(u, &l);
    printf("open url %s %d %x\n", n, e, (int)l);
}

int main(void)
{
    setbuf(stdout, 0);
    snprintf(base, 1024, "%s", getenv("TMPDIR"));
    make("a.zzqqx");
    make("noext");
    op("missing", file("missing.txt", 0));
    op("missing app", file("missing.app", 1));
    op("no app for it", file("a.zzqqx", 0));
    op("unknown scheme", CFURLCreateWithString(NULL, CFSTR("zzqqx://hello"), NULL));
    op("no scheme", CFURLCreateWithString(NULL, CFSTR("hello"), NULL));
    FSRef r;
    char p[1100];
    snprintf(p, 1100, "%s/a.zzqqx", base);
    FSPathMakeRef((UInt8 *)p, &r, NULL);
    FSRef l;
    memset(&l, 0x5a, 80);
    int e = LSOpenFSRef(&r, &l);
    printf("open ref no app %d %d\n", e, ((char *)&l)[0]);
    unlink(p);
    e = LSOpenFSRef(&r, NULL);
    printf("open ref gone %d\n", e);
    memset(&r, 0, 80);
    e = LSOpenFSRef(&r, NULL);
    printf("open ref zero %d\n", e);
    LSLaunchURLSpec s = {0};
    CFURLRef lu = (CFURLRef)0x5;
    e = LSOpenFromURLSpec(&s, &lu);
    printf("spec empty %d %x\n", e, (int)lu);
    s.appURL = file("missing.app", 1);
    lu = (CFURLRef)0x5;
    e = LSOpenFromURLSpec(&s, &lu);
    printf("spec missing app %d %x\n", e, (int)lu);
    CFURLRef it = file("missing.txt", 0);
    s.appURL = 0;
    s.itemURLs = CFArrayCreate(NULL, (const void **)&it, 1, &kCFTypeArrayCallBacks);
    lu = (CFURLRef)0x5;
    e = LSOpenFromURLSpec(&s, &lu);
    printf("spec missing item %d %x\n", e, (int)lu);
    s.itemURLs = CFArrayCreate(NULL, (const void **)&it, 1, NULL);
    e = LSOpenFromURLSpec(&s, &lu);
    printf("spec missing item in a plain array %d %x\n", e, (int)lu);
    it = CFURLCreateWithString(NULL, CFSTR("zzqqx://hello"), NULL);
    s.itemURLs = CFArrayCreate(NULL, (const void **)&it, 1, NULL);
    e = LSOpenFromURLSpec(&s, &lu);
    printf("spec unknown scheme in a plain array %d %x\n", e, (int)lu);
    LSLaunchFSRefSpec f;
    memset(&f, 0, sizeof f);
    e = LSOpenFromRefSpec(&f, NULL);
    printf("refspec empty %d\n", e);
    FSRef z;
    memset(&z, 0, 80);
    f.appRef = &z;
    e = LSOpenFromRefSpec(&f, NULL);
    printf("refspec zero %d\n", e);
    snprintf(p, 1100, "%s/noext", base);
    FSPathMakeRef((UInt8 *)p, &z, NULL);
    e = LSOpenFromRefSpec(&f, NULL);
    printf("refspec plain file as app %d\n", e);
    f.appRef = NULL;
    f.numDocs = 1;
    f.itemRefs = &z;
    make("b.zzqqx");
    snprintf(p, 1100, "%s/b.zzqqx", base);
    FSPathMakeRef((UInt8 *)p, &z, NULL);
    e = LSOpenFromRefSpec(&f, NULL);
    printf("refspec doc without app %d\n", e);
    LSApplicationParameters a;
    memset(&a, 0, sizeof a);
    ProcessSerialNumber psn = {7, 7};
    e = LSOpenApplication(&a, &psn);
    printf("open app empty %d %d\n", e, (int)psn.lowLongOfPSN);
    a.version = 0;
    memset(&z, 0, 80);
    a.application = &z;
    e = LSOpenApplication(&a, &psn);
    printf("open app zero ref %d %d\n", e, (int)psn.lowLongOfPSN);
    snprintf(p, 1100, "%s/noext", base);
    FSPathMakeRef((UInt8 *)p, &z, NULL);
    e = LSOpenApplication(&a, &psn);
    printf("open app plain file %d %d\n", e, (int)psn.lowLongOfPSN);
    unlink(p);
    e = LSOpenApplication(&a, &psn);
    printf("open app gone %d %d\n", e, (int)psn.lowLongOfPSN);
    mkdir(strcat(strcpy(p, base), "/empty.app"), 0755);
    FSPathMakeRef((UInt8 *)p, &z, NULL);
    e = LSOpenApplication(&a, &psn);
    printf("open app empty bundle %d %d\n", e, (int)psn.lowLongOfPSN);
    rmdir(p);
    LSApplicationParameters b;
    memset(&b, 0, sizeof b);
    const void *items[1] = {file("missing.txt", 0)};
    CFArrayRef ar = CFArrayCreate(NULL, items, 1, &kCFTypeArrayCallBacks);
    e = LSOpenItemsWithRole(NULL, 0, kLSRolesAll, NULL, NULL, NULL, 0);
    printf("items none %d\n", e);
    e = LSOpenURLsWithRole(ar, kLSRolesAll, NULL, NULL, NULL, 0);
    printf("urls missing %d\n", e);
    items[0] = CFURLCreateWithString(NULL, CFSTR("zzqqx://hello"), NULL);
    ar = CFArrayCreate(NULL, items, 1, &kCFTypeArrayCallBacks);
    e = LSOpenURLsWithRole(ar, kLSRolesAll, NULL, NULL, NULL, 0);
    printf("urls scheme %d\n", e);
    return 0;
}
