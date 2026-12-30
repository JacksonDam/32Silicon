// fcntl, ioctl and socket options whose argument is a structure.
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <net/if.h>
#include <net/if_media.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/sockio.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <unistd.h>

static void timeouts(void)
{
    int s = socket(AF_INET, SOCK_DGRAM, 0);
    struct sockaddr_in here = {.sin_len = sizeof(here), .sin_family = AF_INET, .sin_addr = {htonl(INADDR_LOOPBACK)}};
    printf("bind %d\n", bind(s, (struct sockaddr *)&here, sizeof(here)));
    const int options[] = {SO_RCVTIMEO, SO_SNDTIMEO};
    for (int k = 0; k < 2; ++k) {
        struct timeval tv = {0, 120000 + k}, back = {-1, -1};
        socklen_t size = sizeof(back);
        int set = setsockopt(s, SOL_SOCKET, options[k], &tv, sizeof(tv));
        int get = getsockopt(s, SOL_SOCKET, options[k], &back, &size);
        printf("timeout %d: set %d, get %d, %d s %d us, whole structure %d\n", k, set, get, (int)back.tv_sec,
               (int)back.tv_usec / 10000, size == sizeof(back));
    }
    struct timeval start, end;
    char byte;
    gettimeofday(&start, NULL);
    ssize_t n = recv(s, &byte, 1, 0);
    int e = errno;
    gettimeofday(&end, NULL);
    double took = (double)(end.tv_sec - start.tv_sec) + (double)(end.tv_usec - start.tv_usec) / 1e6;
    printf("recv %d, %s, waited %d\n", (int)n, e == EAGAIN ? "EAGAIN" : strerror(e), took > 0.1);
    errno = 0;
    int r = setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &start, 4);
    printf("half a structure: %d %s\n", r, errno == EINVAL ? "EINVAL" : strerror(errno));
    struct timeval bad = {0, 2000000};
    errno = 0;
    r = setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &bad, sizeof(bad));
    printf("too many microseconds: %d %s\n", r, errno == EDOM ? "EDOM" : strerror(errno));
    struct linger linger = {1, 3}, back = {0, 0};
    socklen_t size = sizeof(back);
    int t = socket(AF_INET, SOCK_STREAM, 0);
    printf("linger: set %d", setsockopt(t, SOL_SOCKET, SO_LINGER, &linger, sizeof(linger)));
    printf(", get %d, %s %d\n", getsockopt(t, SOL_SOCKET, SO_LINGER, &back, &size), back.l_onoff ? "on" : "off", back.l_linger);
    close(t);
    close(s);
}

static void interfaces(void)
{
    static char room[16384];
    int s = socket(AF_INET, SOCK_DGRAM, 0), loopback = 0, count = 0;
    struct ifconf list;
    list.ifc_len = sizeof(room);
    list.ifc_buf = room;
    int r = ioctl(s, SIOCGIFCONF, &list);
    for (char *p = room; p < room + list.ifc_len; ++count) {
        struct ifreq *i = (struct ifreq *)p;
        size_t length = i->ifr_addr.sa_len > sizeof(i->ifr_addr) ? i->ifr_addr.sa_len : sizeof(i->ifr_addr);
        if (!strcmp(i->ifr_name, "lo0") && i->ifr_addr.sa_family == AF_INET &&
            ((struct sockaddr_in *)(void *)&i->ifr_addr)->sin_addr.s_addr == htonl(INADDR_LOOPBACK))
            loopback = 1;
        p += sizeof(i->ifr_name) + length;
    }
    printf("interfaces: %d, some %d, loopback %d\n", r, count > 0 && list.ifc_len < (int)sizeof(room), loopback);
    struct ifreq one;
    memset(&one, 0, sizeof(one));
    strcpy(one.ifr_name, "lo0");
    r = ioctl(s, SIOCGIFFLAGS, &one);
    printf("flags of lo0: %d, up %d, loopback %d\n", r, (one.ifr_flags & IFF_UP) != 0, (one.ifr_flags & IFF_LOOPBACK) != 0);
    r = ioctl(s, SIOCGIFADDR, &one);
    printf("address of lo0: %d, %s\n", r, inet_ntoa(((struct sockaddr_in *)(void *)&one.ifr_addr)->sin_addr));
    static char names[64 * IFNAMSIZ];
    struct if_clonereq clones = {0, 64, names};
    r = ioctl(s, SIOCIFGCLONERS, &clones);
    printf("cloners: %d, some %d, named %d\n", r, clones.ifcr_total > 0, names[0] != 0);
    struct ifmediareq media;
    int words[32];
    memset(&media, 0, sizeof(media));
    strcpy(media.ifm_name, "lo0");
    media.ifm_count = 32;
    media.ifm_ulist = words;
    errno = 0;
    r = ioctl(s, SIOCGIFMEDIA, &media);
    printf("media of lo0: %d %s\n", r, errno == EOPNOTSUPP ? "EOPNOTSUPP" : errno == EINVAL ? "EINVAL" : strerror(errno));
    close(s);
}

static void files(void)
{
    char path[] = "/tmp/fd_controls.XXXXXX", name[1024] = "";
    int fd = mkstemp(path);
    fstore_t room = {F_ALLOCATEALL, F_PEOFPOSMODE, 0, 1 << 20, 0};
    int r = fcntl(fd, F_PREALLOCATE, &room);
    struct stat st;
    fstat(fd, &st);
    printf("preallocate: %d, got %d, size %d, blocks %d\n", r, room.fst_bytesalloc >= 1 << 20, (int)st.st_size,
           st.st_blocks >= 2048);
    ftruncate(fd, 1 << 20);
    pwrite(fd, "x", 1, 0);
    fsync(fd);
    struct radvisory soon = {0, 1 << 16};
    printf("read advice: %d\n", fcntl(fd, F_RDADVISE, &soon));
    struct log2phys where;
    memset(&where, 0, sizeof(where));
    r = fcntl(fd, F_LOG2PHYS, &where);
    printf("place on the disk: %d, known %d\n", r, where.l2p_devoffset > 0);
    off_t size = 4096;
    r = fcntl(fd, F_SETSIZE, &size);
    printf("set size without privileges: %d %s\n", r, r && errno == EPERM ? "EPERM" : strerror(errno));
    struct flock lock = {0, 10, 0, F_WRLCK, SEEK_SET};
    printf("lock %d", fcntl(fd, F_SETLK, &lock));
    lock.l_type = F_UNLCK;
    printf(", unlock %d\n", fcntl(fd, F_SETLK, &lock));
    r = fcntl(fd, F_GETPATH, name);
    printf("path: %d, %s\n", r, strstr(name, "fd_controls.") ? "right" : name);
    printf("no cache %d, read ahead %d, full sync %d\n", fcntl(fd, F_NOCACHE, 1), fcntl(fd, F_RDAHEAD, 0), fcntl(fd, F_FULLFSYNC, 0));
    int waiting = -1, on = 1, ends[2];
    pipe(ends);
    write(ends[1], "abc", 3);
    r = ioctl(ends[0], FIONREAD, &waiting);
    printf("waiting: %d %d", r, waiting);
    r = ioctl(ends[0], FIONBIO, &on);
    printf(", not blocking: %d %d\n", r, (fcntl(ends[0], F_GETFL) & O_NONBLOCK) != 0);
    close(fd);
    unlink(path);
}

int main(void)
{
    timeouts();
    interfaces();
    files();
    return 0;
}
