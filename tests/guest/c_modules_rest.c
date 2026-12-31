// sdk: 10.6
#include <CoreFoundation/CoreFoundation.h>
#include <CoreFoundation/CFPlugInCOM.h>
#include <crt_externs.h>
#include <err.h>
#include <errno.h>
#include <fcntl.h>
#include <fmtmsg.h>
#include <mach-o/dyld.h>
#include <mach-o/swap.h>
#include <mach/mach.h>
#include <malloc/malloc.h>
#include <notify.h>
#include <resolv.h>
#include <servers/bootstrap.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#pragma clang diagnostic ignored "-Wdeprecated-declarations"

extern void malloc_printf(const char *, ...);
extern void _dyld_lookup_and_bind_with_hint(const char *, const char *, void **, NSModule *);

int find_me(void) { return 77; }


static void modules(void)
{
    printf("defined %d %d hint %d %d", NSIsSymbolNameDefined("_find_me"), NSIsSymbolNameDefined("_nothing_like_it"), NSIsSymbolNameDefinedWithHint("_strlen", "libSystem"), NSIsSymbolNameDefinedWithHint("_nothing_like_it", "libSystem"));
    void *address = NULL;
    NSModule module = NULL;
    _dyld_lookup_and_bind("_find_me", &address, &module);
    printf(" bound %d %d", address == (void *)find_me, module != NULL);
    address = NULL;
    _dyld_lookup_and_bind_fully("_strlen", &address, &module);
    printf(" %d", address && ((size_t (*)(const char *))address)("four") == 4);
    address = NULL;
    _dyld_lookup_and_bind_with_hint("_strlen", "libSystem", &address, &module);
    printf(" %d\n", address && ((size_t (*)(const char *))address)("four") == 4);
    NSSymbol s = NSLookupAndBindSymbolWithHint("_find_me", "nothing");
    module = s ? NSModuleForSymbol(s) : NULL;
    printf("symbol %d calls %d module %d named %s", s != NULL, s ? ((int (*)(void))NSAddressOfSymbol(s))() : 0, module != NULL, module && strstr(NSNameOfModule(module), "c_modules_rest") ? "the program" : "something else");
    s = NSLookupAndBindSymbol("_strlen");
    module = s ? NSModuleForSymbol(s) : NULL;
    printf(" library %d\n", module && NSLibraryNameForModule(module) && strstr(NSLibraryNameForModule(module), "/usr/lib/") != NULL);
    printf("program %s header %d\n", strncmp(*_NSGetProgname(), "c_modules_rest", 14) ? *_NSGetProgname() : "named", _NSGetMachExecuteHeader()->magic == 0xfeedface && _NSGetMachExecuteHeader()->filetype == MH_EXECUTE);
}

static void complain(int code, const char *format, ...)
{
    va_list a;
    va_start(a, format);
    vwarnc(code, format, a);
    va_end(a);
    va_start(a, format);
    vwarnx(format, a);
    va_end(a);
    errno = ENOENT;
    va_start(a, format);
    vwarn(format, a);
    va_end(a);
}
static void give_up(int which, const char *format, ...)
{
    va_list a;
    va_start(a, format);
    errno = EACCES;
    if (which == 0) verr(3, format, a);
    if (which == 1) verrc(4, EPERM, format, a);
    verrx(5, format, a);
}

static void messages(void)
{
    int fds[2];
    pipe(fds);
    int old = dup(2);
    dup2(fds[1], 2);
    complain(EINVAL, "at %d", 5);
    for (int k = 0; k < 3; ++k) {
        pid_t child = fork();
        if (!child) give_up(k, "child %d", k);
        int status = 0;
        waitpid(child, &status, 0);
        printf("exit %d ", WEXITSTATUS(status));
    }
    int r = fmtmsg(MM_PRINT, "s32:test", MM_ERROR, "text", "do it", "s32:test:001");
    printf("fmtmsg %d\n", r);
    malloc_printf("zone %d %s\n", 7, "text");
    dup2(old, 2);
    close(fds[1]);
    char text[4096];
    ssize_t n = read(fds[0], text, sizeof(text) - 1);
    text[n > 0 ? n : 0] = 0;
    for (char *line = strtok(text, "\n"); line; line = strtok(NULL, "\n")) {
        char *colon = strstr(line, "): ");
        int pid = 0, used = 0;
        unsigned thread = 0;
        if (sscanf(line, "%*[^(](%d,%x) malloc: %n", &pid, &thread, &used) == 2 && used) {
            printf("| program %d thread %d %s\n", pid == getpid(), thread != 0, line + used);
            continue;
        }
        printf("| %s\n", !strncmp(line, "c_modules_rest", 14) ? (colon ? colon + 3 : strchr(line, ':') + 2) : line);
    }
}

static void files(void)
{
    char path[] = "/tmp/s32statXXXXXX";
    int fd = mkstemp(path);
    struct stat st;
    filesec_t security = filesec_init();
    printf("fstatx %d", fstatx_np(fd, &st, security));
    printf(" size %d", (int)st.st_size);
    mode_t mode = 0;
    int r = filesec_get_property(security, FILESEC_MODE, &mode);
    printf(" mode %d %o lstatx %d", r, mode & 0777, lstatx_np(path, &st, security));
    mode = 0640;
    filesec_t wanted = filesec_init();
    filesec_set_property(wanted, FILESEC_MODE, &mode);
    r = fchmodx_np(fd, wanted);
    fstat(fd, &st);
    printf(" fchmodx %d %o", r, st.st_mode & 0777);
    unlink(path);
    r = mkfifox_np(path, wanted);
    stat(path, &st);
    printf(" mkfifox %d %d", r, S_ISFIFO(st.st_mode));
    unlink(path);
    mode = 0700;
    filesec_set_property(wanted, FILESEC_MODE, &mode);
    r = mkdirx_np(path, wanted);
    stat(path, &st);
    printf(" mkdirx %d %d %o\n", r, S_ISDIR(st.st_mode), st.st_mode & 0777);
    rmdir(path);
    filesec_free(security), filesec_free(wanted);
    struct vfsconf v = {0};
    errno = 0;
    r = getvfsbyname("hfs", &v);
    printf("hfs %d %s", r, v.vfc_name);
    printf(" nothing %d\n", getvfsbyname("nothing", &v));
}

static void more_mach(void)
{
    mach_port_t me = mach_task_self(), p = 0, other = 0;
    mach_port_allocate(me, MACH_PORT_RIGHT_RECEIVE, &p);
    int fd = -1, token = -1;
    unsigned status = notify_register_mach_port("org.example.s32.port", &other, 0, &token);
    notify_post("org.example.s32.port");
    struct { mach_msg_header_t h; char room[256]; } m;
    int r = mach_msg(&m.h, MACH_RCV_MSG | MACH_RCV_TIMEOUT, 0, sizeof(m), other, 2000, MACH_PORT_NULL);
    printf("notify by port %u message %d token %d", status, r, m.h.msgh_id == token);
    notify_cancel(token);
    mach_port_t kept[2] = {p, MACH_PORT_NULL};
    printf(" register %d", mach_ports_register(me, kept, 0));
    thread_t self = mach_thread_self();
    printf(" abort %d fd %d\n", thread_abort_safely(self) >= 0, fd);
    struct { mach_msg_header_t h; mach_msg_body_t body; mach_msg_ool_descriptor_t data; } complex = {{MACH_MSGH_BITS_COMPLEX, sizeof(complex)}, {1}};
    vm_address_t room = 0;
    vm_allocate(me, &room, 4096, VM_FLAGS_ANYWHERE);
    complex.data.address = (void *)room, complex.data.size = 4096, complex.data.type = MACH_MSG_OOL_DESCRIPTOR;
    mach_msg_destroy(&complex.h);
    vm_size_t size;
    vm_region_basic_info_data_64_t info;
    mach_msg_type_number_t n = VM_REGION_BASIC_INFO_COUNT_64;
    mach_port_t object;
    vm_address_t at = room;
    r = vm_region_64(me, &at, &size, VM_REGION_BASIC_INFO_64, (vm_region_info_t)&info, &n, &object);
    printf("message destroyed: memory gone %d\n", r || at > room);
}

static void type_names(void)
{
#define T(name) { CFStringRef d = CFCopyTypeIDDescription(name()); printf(" %s", d ? CFStringGetCStringPtr(d, 0) ? CFStringGetCStringPtr(d, 0) : "?" : "none"); }
    printf("types:");
    T(CFAttributedStringGetTypeID) T(CFBagGetTypeID) T(CFBinaryHeapGetTypeID) T(CFBitVectorGetTypeID) T(CFCalendarGetTypeID) T(CFCharacterSetGetTypeID) T(CFDateFormatterGetTypeID) T(CFFileDescriptorGetTypeID)
    T(CFMachPortGetTypeID) T(CFMessagePortGetTypeID) T(CFNumberFormatterGetTypeID) T(CFPlugInGetTypeID) T(CFReadStreamGetTypeID) T(CFRunLoopObserverGetTypeID) T(CFRunLoopTimerGetTypeID) T(CFSocketGetTypeID)
    T(CFStringTokenizerGetTypeID) T(CFURLEnumeratorGetTypeID) T(CFUUIDGetTypeID) T(CFUserNotificationGetTypeID) T(CFWriteStreamGetTypeID) T(CFXMLNodeGetTypeID) T(CFXMLParserGetTypeID)
    printf("\n");
    CFURLRef url = CFURLCreateFromFileSystemRepresentation(NULL, (const UInt8 *)"/usr/bin/true", 13, false);
    CFArrayRef kinds = CFBundleCopyExecutableArchitecturesForURL(url);
    int intel = 0;
    for (CFIndex k = 0; kinds && k < CFArrayGetCount(kinds); ++k) { int v; CFNumberGetValue(CFArrayGetValueAtIndex(kinds, k), kCFNumberIntType, &v); intel += v == kCFBundleExecutableArchitectureX86_64; }
    printf("executable kinds %d %d\n", kinds != NULL, intel);
    CFMutableAttributedStringRef a = CFAttributedStringCreateMutable(NULL, 0);
    printf("a mutable one is of the same type %d\n", CFGetTypeID(a) == CFAttributedStringGetTypeID());
}

int main(void)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    modules();
    messages();
    files();
    more_mach();
    type_names();
    return 0;
}
