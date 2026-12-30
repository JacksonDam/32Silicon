// target: 10.13
// Functions that libSystem has had since Mac OS X 10.7 to 10.13.
#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <ifaddrs.h>
#include <locale.h>
#include <mach-o/getsect.h>
#include <math.h>
#include <membership.h>
#include <net/if.h>
#include <os/lock.h>
#include <pthread.h>
#include <pthread/qos.h>
#include <pwd.h>
#include <regex.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/clonefile.h>
#include <sys/random.h>
#include <sys/stat.h>
#include <sysdir.h>
#include <unistd.h>
#include <vis.h>
#include <wchar.h>
#include <xlocale.h>

static os_unfair_lock lock = OS_UNFAIR_LOCK_INIT;
static int counter;

static void *count(void *unused)
{
    for (int k = 0; k < 20000; ++k) {
        os_unfair_lock_lock(&lock);
        ++counter;
        os_unfair_lock_unlock(&lock);
    }
    return NULL;
}

static void *own_class(void *out)
{
    int relative = 9;
    pthread_get_qos_class_np(pthread_self(), out, &relative);
    return (void *)(long)relative;
}

static void locks(void)
{
    pthread_t threads[4];
    for (int k = 0; k < 4; ++k) pthread_create(&threads[k], NULL, count, NULL);
    for (int k = 0; k < 4; ++k) pthread_join(threads[k], NULL);
    printf("counted %d", counter);
    printf(", free %d", os_unfair_lock_trylock(&lock));
    printf(", taken %d\n", os_unfair_lock_trylock(&lock));
    os_unfair_lock_assert_owner(&lock);
    os_unfair_lock_unlock(&lock);

    pthread_mutexattr_t attributes;
    int policy = 0;
    pthread_mutexattr_init(&attributes);
    printf("policy %d", pthread_mutexattr_setpolicy_np(&attributes, 3));
    printf(" %d", pthread_mutexattr_getpolicy_np(&attributes, &policy));
    printf(" %d, wrong %d\n", policy, pthread_mutexattr_setpolicy_np(&attributes, 77) == EINVAL);
    int ceiling = -1, type = -1;
    pthread_mutexattr_getprioceiling(&attributes, &ceiling);
    printf("ceiling beside it %d", ceiling);
    pthread_mutexattr_setprioceiling(&attributes, 20);
    pthread_mutexattr_settype(&attributes, PTHREAD_MUTEX_RECURSIVE);
    pthread_mutexattr_getpolicy_np(&attributes, &policy);
    pthread_mutexattr_getprioceiling(&attributes, &ceiling);
    pthread_mutexattr_gettype(&attributes, &type);
    printf(", then policy %d, ceiling %d, type %d\n", policy, ceiling, type);

    pthread_attr_t thread;
    qos_class_t class = 0;
    int relative = 5;
    void *result = NULL;
    pthread_attr_init(&thread);
    printf("class %d", pthread_attr_set_qos_class_np(&thread, QOS_CLASS_UTILITY, -3));
    pthread_attr_get_qos_class_np(&thread, &class, &relative);
    printf(", kept %d %d", class == QOS_CLASS_UTILITY, relative);
    class = 0;
    pthread_create(&threads[0], &thread, own_class, &class);
    pthread_join(threads[0], &result);
    printf(", in the thread %d %d\n", class == QOS_CLASS_UTILITY, (int)(long)result);
}

static void put(int fd, const char *format, ...)
{
    va_list list;
    va_start(list, format);
    vdprintf(fd, format, list);
    va_end(list);
}

static void streams(void)
{
    char *text = NULL, room[32] = "";
    size_t size = 0;
    FILE *f = open_memstream(&text, &size);
    fprintf(f, "number %d", 42);
    fflush(f);
    printf("\"%s\" %d\n", text, (int)size);
    for (int k = 0; k < 300; ++k) fputc('a' + k % 26, f);
    fflush(f);
    printf("%d long, ends in %s\n", (int)size, text + size - 3);
    fseek(f, 0, SEEK_SET);
    fputs("NUMBER", f);
    fclose(f);
    printf("%.9s, %d\n", text, (int)strlen(text));
    free(text);
    f = fmemopen(room, sizeof(room), "w+");
    fprintf(f, "%s %d", "written", 7);
    rewind(f);
    char word[16] = "";
    int n = 0;
    fscanf(f, "%15s %d", word, &n);
    fclose(f);
    printf("%s %d, \"%s\"\n", word, n, room);

    char path[] = "/tmp/libc_newer.XXXXXX", other[64];
    int fd = mkstemp(path);
    locale_t c = newlocale(LC_ALL_MASK, "C", NULL);
    put(fd, "%s-%03d\n", "line", 5);
    dprintf_l(fd, c, "%.1f\n", 2.5);
    f = fopen(path, "r");
    size_t length = 0;
    wchar_t *line = fgetwln(f, &length);
    printf("wide line of %d, starts with %lc", (int)length, line[0]);
    line = fgetwln(f, &length);
    printf(", then %d with %lc\n", (int)length, line[1]);
    fclose(f);
    snprintf(other, sizeof(other), "%s.clone", path);
    struct stat a, b;
    int r = clonefile(path, other, 0);
    if (r && errno == ENOTSUP) printf("cloned 0, 1\n");
    else printf("cloned %d, %d\n", r, !stat(path, &a) && !stat(other, &b) && a.st_size == b.st_size);
    unlink(other);
    unlink(path);
    close(fd);
    freelocale(c);
}

static void texts(void)
{
    wchar_t wide[8];
    wchar_t *end = wcpncpy(wide, L"abc", 8);
    printf("copied %d, padded %d", (int)(end - wide), wide[7] == 0);
    printf(", compared %d %d\n", wcscasecmp_l(L"HeLLo", L"hEllO", NULL), wcsncasecmp_l(L"abX", L"ABy", 2, NULL));
    char *quoted = NULL;
    int r = stravis(&quoted, "tab\there\n", VIS_CSTYLE | VIS_WHITE);
    printf("quoted %d %s\n", r, quoted);
    free(quoted);
    regex_t expression;
    regmatch_t match[2];
    printf("pattern %d", regncomp(&expression, "b(c+)dXXXX", 6, REG_EXTENDED));
    printf(", match %d at %d to %d", regnexec(&expression, "aabcccdzz", 7, 2, match, 0), (int)match[1].rm_so, (int)match[1].rm_eo);
    printf(", too short %d\n", regnexec(&expression, "aabcccdzz", 6, 2, match, 0) == REG_NOMATCH);
    regfree(&expression);
    printf("wide pattern %d", regwcomp(&expression, L"x(y+)z", REG_EXTENDED));
    printf(", match %d %d\n", regwexec(&expression, L"axyyzb", 0, NULL, 0), regwexec(&expression, L"xz", 0, NULL, 0) == REG_NOMATCH);
    regfree(&expression);
}

static void system_data(void)
{
    unsigned char a[16] = {0}, b[16] = {0};
    int r = getentropy(a, 16), q = getentropy(b, 16);
    printf("random %d %d, differs %d", r, q, memcmp(a, b, 16) != 0);
    char big[300];
    r = getentropy(big, 300);
    printf(", too much %d %d\n", r, errno == EIO);
    uuid_t id;
    mbr_uid_to_uuid(getuid(), id);
    struct passwd *user = getpwuuid(id);
    printf("user %d", user && user->pw_uid == getuid());
    mbr_gid_to_uuid(0, id);
    struct group *group = getgruuid(id);
    printf(", group %s\n", group ? group->gr_name : "none");
    char path[1024] = "";
    sysdir_search_path_enumeration_state state = sysdir_start_search_path_enumeration(SYSDIR_DIRECTORY_CACHES, SYSDIR_DOMAIN_MASK_USER | SYSDIR_DOMAIN_MASK_LOCAL);
    while ((state = sysdir_get_next_search_path_enumeration(state, path))) printf("%s ", path);
    printf("\n");
    struct ifmaddrs *list = NULL;
    r = getifmaddrs(&list);
    int named = 0, count = 0;
    for (struct ifmaddrs *i = list; i; i = i->ifma_next, ++count) named += i->ifma_name && i->ifma_name->sa_family == AF_LINK && i->ifma_addr;
    printf("multicast %d, %d, all named %d\n", r, count > 0, named == count);
    if (list) freeifmaddrs(list);
}

static void numbers(void)
{
    double s = 0, c = 0;
    float sf = 0, cf = 0;
    __sincos(1.25, &s, &c);
    __sincosf(0.5f, &sf, &cf);
    printf("%.12f %.12f %.6f %.6f\n", s, c, sf, cf);
    __sincospi(0.25, &s, &c);
    __sincospif(1.5f, &sf, &cf);
    printf("%.12f %.12f %.6f %.6f\n", s, c, sf, cf + 0);
    volatile long double values[] = {1.5L, 0, INFINITY, NAN, -2};
    for (int k = 0; k < 5; ++k) printf("%d%d%d%d ", isnan(values[k]) != 0, isinf(values[k]) != 0, isnormal(values[k]) != 0, fpclassify(values[k]) == FP_ZERO);
    printf("\n");
}

int main(void)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    locks();
    streams();
    texts();
    system_data();
    numbers();
#if !__LP64__
    extern const struct mach_header _mh_execute_header;
    const struct mach_header *header = &_mh_execute_header;
#else
    extern const struct mach_header_64 _mh_execute_header;
    const struct mach_header_64 *header = &_mh_execute_header;
#endif
    unsigned long size = 0;
    printf("text segment %d", (const void *)getsegmentdata(header, "__TEXT", &size) == (const void *)header);
    printf(" %d, none %d\n", size >= 4096, getsegmentdata(header, "__NONE", &size) == NULL);
    return 0;
}
