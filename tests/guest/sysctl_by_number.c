// sdk: 10.6
// Values that sysctl gives by number only: network interfaces, routes and the user's limits; and rooms that are too small.
#include <errno.h>
#include <sys/socket.h>
#include <net/if.h>
#include <net/if_dl.h>
#include <net/if_types.h>
#include <net/route.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/sysctl.h>
#include <unistd.h>

static const char *why(int r) { return !r ? "ok" : errno == ENOENT ? "ENOENT" : errno == ENOMEM ? "ENOMEM" : strerror(errno); }

static char *all(const char *what, int *mib, size_t *size)
{
    *size = 0;
    int r = sysctl(mib, 6, NULL, size, NULL, 0);
    printf("%s: %s", what, why(r));
    if (r) {
        printf("\n");
        return NULL;
    }
    *size += 4096;
    char *room = calloc(1, *size);
    r = sysctl(mib, 6, room, size, NULL, 0);
    printf(", %s", why(r));
    return room;
}

static void interfaces(const char *what, int kind)
{
    int mib[6] = {CTL_NET, PF_ROUTE, 0, AF_LINK, kind, 0}, count = 0, loopback = 0;
    size_t size;
    char *room = all(what, mib, &size), *p = room;
    if (!room) return;
    for (; p < room + size; p += ((struct if_msghdr *)(void *)p)->ifm_msglen) {
        const struct if_msghdr *m = (const struct if_msghdr *)(const void *)p;
        if (!m->ifm_msglen) break;
        if (m->ifm_type != (kind == NET_RT_IFLIST2 ? RTM_IFINFO2 : RTM_IFINFO)) continue;
        ++count;
        const size_t head = kind == NET_RT_IFLIST2 ? sizeof(struct if_msghdr2) : sizeof(struct if_msghdr);
        const struct sockaddr_dl *link = (const struct sockaddr_dl *)(const void *)(p + head);
        if (link->sdl_family == AF_LINK && link->sdl_nlen == 3 && !memcmp(link->sdl_data, "lo0", 3))
            loopback = link->sdl_type == IFT_LOOP && (m->ifm_flags & IFF_LOOPBACK) && m->ifm_index == if_nametoindex("lo0");
    }
    printf(", some %d, to the end %d, loopback %d\n", count > 0, p == room + size, loopback);
    free(room);
}

static void routes(const char *what, int kind, int flags)
{
    int mib[6] = {CTL_NET, PF_ROUTE, 0, AF_INET, kind, flags}, home = 0;
    size_t size;
    char *room = all(what, mib, &size), *p = room;
    if (!room) return;
    for (; p < room + size; p += ((struct rt_msghdr *)(void *)p)->rtm_msglen) {
        const struct rt_msghdr *m = (const struct rt_msghdr *)(const void *)p;
        if (!m->rtm_msglen) break;
        const struct sockaddr_in *to = (const struct sockaddr_in *)(const void *)(m + 1);
        if ((m->rtm_addrs & RTA_DST) && to->sin_family == AF_INET && to->sin_addr.s_addr == htonl(INADDR_LOOPBACK)) home = 1;
    }
    printf(", to the end %d", p == room + size);
    if (!flags) printf(", this Mac %d", home);
    printf("\n");
    free(room);
}

static void small(const char *name)
{
    char text[8] = "\1\1\1\1\1\1\1";
    size_t size = 3;
    int r = sysctlbyname(name, text, &size, NULL, 0);
    printf("%s in 3 bytes: %s, gave %d, untouched %d\n", name, why(r), (int)size, !memcmp(text, "\1\1\1\1\1\1\1", 8));
}

int main(void)
{
    interfaces("interfaces", NET_RT_IFLIST);
    interfaces("interfaces with wide counters", NET_RT_IFLIST2);
    routes("routes", NET_RT_DUMP, 0);
    routes("neighbours", NET_RT_FLAGS, RTF_LLINFO);

    char path[256] = "";
    size_t size = sizeof(path);
    int mib[2] = {CTL_USER, USER_CS_PATH}, r = sysctl(mib, 2, path, &size, NULL, 0);
    char same[256] = "";
    confstr(_CS_PATH, same, sizeof(same));
    printf("user path: %s, like confstr %d\n", why(r), !strcmp(path, same));
    static const struct {
        const char *name;
        int number, limit;
    } user[] = {{"POSIX.2 version", USER_POSIX2_VERSION, _SC_2_VERSION}, {"bc base", USER_BC_BASE_MAX, _SC_BC_BASE_MAX},
                {"line", USER_LINE_MAX, _SC_LINE_MAX}, {"streams", USER_STREAM_MAX, 0}};
    for (int k = 0; k < 4; ++k) {
        int value = -1;
        size = sizeof(value);
        mib[1] = user[k].number;
        r = sysctl(mib, 2, &value, &size, NULL, 0);
        printf("%s: %s, size %d, right %d\n", user[k].name, why(r), (int)size, user[k].limit ? value == sysconf(user[k].limit) : value > 0);
    }

    int processes = -1, named = -2;
    mib[0] = CTL_KERN;
    mib[1] = KERN_MAXPROC;
    size = sizeof(processes);
    r = sysctl(mib, 2, &processes, &size, NULL, 0);
    size = sizeof(named);
    sysctlbyname("kern.maxproc", &named, &size, NULL, 0);
    printf("processes: %s, by name the same %d\n", why(r), processes == named);
    mib[1] = 9999;
    r = sysctl(mib, 2, NULL, &size, NULL, 0);
    printf("no such number: %s\n", why(r));

    small("hw.machine");
    small("kern.osrelease");
    small("kern.version");
    small("hw.ncpu");
    small("hw.memsize");
    small("kern.boottime");
    return 0;
}
