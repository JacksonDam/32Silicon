#include <net/if.h>
#include <netinet/in.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <unistd.h>

/* A program with room for only some of the list still finds every IPv4 address in it. */
static char whole[65536], little[65536];

static int step(const struct ifreq *i)
{
    size_t length = i->ifr_addr.sa_len;
    return IFNAMSIZ + (int)(length > sizeof(struct sockaddr) ? length : sizeof(struct sockaddr));
}

static int list(int fd, char *buffer, int room)
{
    struct ifconf c = {.ifc_len = room, .ifc_buf = buffer};
    return ioctl(fd, SIOCGIFCONF, &c) ? -1 : c.ifc_len;
}

int main(void)
{
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    int all = list(fd, whole, sizeof(whole)), needed = 0, addresses = 0, found = 0;
    for (int at = 0; at < all; at += step((void *)(whole + at))) {
        const struct ifreq *i = (const void *)(whole + at);
        int has = 0;
        for (int o = 0; o < all; o += step((void *)(whole + o))) {
            const struct ifreq *j = (const void *)(whole + o);
            has |= j->ifr_addr.sa_family == AF_INET && !strncmp(i->ifr_name, j->ifr_name, IFNAMSIZ);
        }
        if (has && i->ifr_addr.sa_family != AF_INET6) needed += step(i);
    }
    int some = list(fd, little, needed);
    for (int at = 0; at < all; at += step((void *)(whole + at))) {
        const struct ifreq *i = (const void *)(whole + at);
        if (i->ifr_addr.sa_family != AF_INET) continue;
        ++addresses;
        for (int o = 0; o < some; o += step((void *)(little + o))) {
            const struct ifreq *j = (const void *)(little + o);
            if (j->ifr_addr.sa_family == AF_INET && !memcmp(&i->ifr_addr, &j->ifr_addr, sizeof(struct sockaddr_in))) {
                ++found;
                break;
            }
        }
    }
    printf("listed %d, shorter is enough %d, fits %d, every address %d\n", all > 0, needed < all, some <= needed,
           addresses > 0 && found == addresses);
    close(fd);
    return 0;
}
