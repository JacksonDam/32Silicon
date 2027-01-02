// sdk: 10.6
#include <sys/types.h>
#include <sys/socket.h>
#include <errno.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <net/if_dl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

/* S32_VPN makes a tunnel the Mac's only network, under the name en0. Here lo0 stands for a tunnel, and a real one is asked too if the
   Mac has one. getifaddrs still says what there is. */
static char plain[65536], whole[65536], part[65536];
static struct ifaddrs *all;
static int fd;

static int is(const struct ifaddrs *i, const char *name, int family)
{
    return i->ifa_addr && i->ifa_addr->sa_family == family && !strcmp(i->ifa_name, name);
}

static const struct ifaddrs *real(const char *name, int family)
{
    const struct ifaddrs *i = all;
    while (i && !is(i, name, family)) i = i->ifa_next;
    return i;
}

static const char *newest(void)
{
    const char *name = NULL;
    unsigned most = 0;
    for (const struct ifaddrs *i = all; i; i = i->ifa_next) {
        if (!is(i, i->ifa_name, AF_INET) || !(i->ifa_flags & IFF_UP) || (i->ifa_flags & IFF_LOOPBACK)) continue;
        if (!(i->ifa_flags & IFF_POINTOPOINT) && strncmp(i->ifa_name, "feth", 4)) continue;
        if (if_nametoindex(i->ifa_name) > most) most = if_nametoindex(name = i->ifa_name);
    }
    return name;
}

static uint32_t ipv4(const struct sockaddr *a) { return ((const struct sockaddr_in *)a)->sin_addr.s_addr; }

static int step(const struct ifreq *i)
{
    size_t length = i->ifr_addr.sa_len;
    return IFNAMSIZ + (int)(length > sizeof(struct sockaddr) ? length : sizeof(struct sockaddr));
}

static int list(char *buffer, int room)
{
    struct ifconf c = {.ifc_len = room, .ifc_buf = buffer};
    return ioctl(fd, SIOCGIFCONF, &c) ? -1 : c.ifc_len;
}

static int ask(unsigned long request, const char *name, struct ifreq *i)
{
    memset(i, 0, sizeof(*i));
    strcpy(i->ifr_name, name);
    return ioctl(fd, request, i) || strcmp(i->ifr_name, name) ? -1 : 0;
}

static void check_list(const char *tunnel)
{
    const struct ifaddrs *link = real("en0", AF_LINK), *i = all;
    int size = list(whole, sizeof(whole)), others = 0, loopback = 0, hardware = 0, addresses = 0, wanted = 0, at = 0, cut = 1;
    for (; i; i = i->ifa_next) wanted += is(i, tunnel, AF_INET);
    for (; at < size; at += step((void *)(whole + at))) {
        const struct ifreq *r = (const void *)(whole + at);
        const struct sockaddr *a = &r->ifr_addr;
        if (!strcmp(r->ifr_name, "lo0")) loopback += a->sa_family == AF_INET && ipv4(a) == htonl(INADDR_LOOPBACK);
        else if (strcmp(r->ifr_name, "en0")) ++others;
        else if (a->sa_family == AF_LINK) hardware += link && !memcmp(LLADDR((struct sockaddr_dl *)a), LLADDR((struct sockaddr_dl *)link->ifa_addr), 6);
        else for (i = all; i; i = i->ifa_next) addresses += is(i, tunnel, AF_INET) && ipv4(i->ifa_addr) == ipv4(a);
    }
    for (int room = 1; room <= size; ++room) {
        memset(part, 0x55, sizeof(part));
        int some = list(part, room);
        cut &= some >= 0 && some <= room && (room < size || some == size) && !memcmp(part, whole, some) && part[some] == 0x55 && part[room] == 0x55;
    }
    printf("  list: whole entries %d, fits into 640 bytes %d, loopback %d, others %d, hardware address %d, the tunnel's address %d, cut %d\n",
           at == size, size <= 640, loopback, others, hardware == (link != NULL), addresses == wanted, cut);
}

static void check(const char *what, const char *tunnel)
{
    struct ifreq i;
    printf("%s\n", what);
    if (!tunnel) {
        int size = list(plain, sizeof(plain));
        setenv("S32_VPN", "0", 1);
        int same = size > 0 && list(whole, sizeof(whole)) == size && !memcmp(plain, whole, size);
        const struct ifaddrs *en0 = real("en0", AF_INET);
        printf("  as it is: list %d, en0 %d\n", same, ask(SIOCGIFADDR, "en0", &i) ? !en0 : en0 && ipv4(&i.ifr_addr) == ipv4(en0->ifa_addr));
        return;
    }
    const struct ifaddrs *t = real(tunnel, AF_INET);
    uint32_t address = ipv4(t->ifa_addr), mask = ipv4(t->ifa_netmask);
    check_list(tunnel);
    printf("  en0: address %d", !ask(SIOCGIFADDR, "en0", &i) && i.ifr_addr.sa_family == AF_INET && ipv4(&i.ifr_addr) == address);
    printf(", mask %d", !ask(SIOCGIFNETMASK, "en0", &i) && ipv4(&i.ifr_addr) == mask);
    printf(", broadcast %d", !ask(SIOCGIFBRDADDR, "en0", &i) && i.ifr_addr.sa_family == AF_INET && ipv4(&i.ifr_addr) == (address | ~mask));
    int given = ask(SIOCGIFFLAGS, "en0", &i) ? 0 : i.ifr_flags, kinds = IFF_UP | IFF_BROADCAST | IFF_MULTICAST;
    printf(", flags %d", (given & (kinds | IFF_POINTOPOINT)) == kinds);
    printf(", its real name %d\n", !ask(SIOCGIFFLAGS, tunnel, &i) && !((i.ifr_flags ^ t->ifa_flags) & (IFF_POINTOPOINT | IFF_BROADCAST)));
    char name[256];
    gethostname(name, sizeof(name));
    for (int k = 0; k < 2; ++k) {
        struct hostent *h = k ? gethostbyname2(name, AF_INET) : gethostbyname(name);
        int first = h && h->h_addr_list[0] && !memcmp(h->h_addr_list[0], &address, 4), count = 0, known = 0;
        for (; h && h->h_addr_list[count]; ++count)
            for (t = all; t; t = t->ifa_next) known += is(t, tunnel, AF_INET) && !memcmp(h->h_addr_list[count], &((struct sockaddr_in *)t->ifa_addr)->sin_addr, 4);
        printf("  the Mac's name: the same address %d, no other %d\n", first, known == count);
    }
}

int main(int argc, char **argv)
{
    fd = socket(AF_INET, SOCK_DGRAM, 0);
    getifaddrs(&all);
    struct ifreq i;
    const char *tunnel = newest();
    if (argc > 1) { /* tests/patch_apps.py */
        int r = ask(SIOCGIFADDR, "en0", &i);
        puts(!tunnel ? "no tunnel" : !r && ipv4(&i.ifr_addr) == ipv4(real(tunnel, AF_INET)->ifa_addr) ? "the tunnel" : "en0");
        return 0;
    }
    printf("sizes %d %d, numbers %x %x %x %x %x\n", (int)sizeof(struct ifreq), (int)sizeof(struct ifconf), (unsigned)SIOCGIFCONF, (unsigned)SIOCGIFADDR,
           (unsigned)SIOCGIFNETMASK, (unsigned)SIOCGIFBRDADDR, (unsigned)SIOCGIFFLAGS);
    unsetenv("S32_VPN");
    check("not asked for", NULL);
    setenv("S32_VPN", "utun999", 1);
    check("an interface that is not there", NULL);
    setenv("S32_VPN", "lo0", 1);
    check("a name", "lo0");
    strcpy(i.ifr_name, "en0");
    int r = ioctl(-1, SIOCGIFADDR, &i);
    printf("  a closed socket: %d %d\n", r, errno == EBADF);
    setenv("S32_VPN", "1", 1);
    if (getenv("SHOW")) printf("the newest tunnel is %s\n", tunnel ? tunnel : "none");
    int size = list(whole, sizeof(whole));
    if (!tunnel && (size != list(plain, sizeof(plain)) || memcmp(plain, whole, size))) printf("changed without a tunnel\n");
    if (!tunnel) setenv("S32_VPN", "lo0", 1);
    check("the newest tunnel", tunnel ? tunnel : "lo0");
    return 0;
}
