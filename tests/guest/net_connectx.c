#include <arpa/inet.h>
#include <dlfcn.h>
#include <errno.h>
#include <netinet/in.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/uio.h>
#include <unistd.h>

struct ends {
    unsigned source_interface;
    const struct sockaddr *source;
    socklen_t source_length;
    const struct sockaddr *destination;
    socklen_t destination_length;
};
typedef int (*connectx_function)(int, const struct ends *, uint32_t, unsigned, const struct iovec *, unsigned, size_t *,
                                 uint32_t *);
typedef int (*disconnectx_function)(int, uint32_t, uint32_t);

static int listener(struct sockaddr_in *address)
{
    int s = socket(AF_INET, SOCK_STREAM, 0);
    socklen_t length = sizeof(*address);
    memset(address, 0, sizeof(*address));
    address->sin_len = sizeof(*address);
    address->sin_family = AF_INET;
    address->sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    bind(s, (struct sockaddr *)address, sizeof(*address));
    listen(s, 4);
    getsockname(s, (struct sockaddr *)address, &length);
    return s;
}

static int all(int s, char *into, int size)
{
    int got = 0, r;
    while (got < size && (r = (int)read(s, into + got, size - got)) > 0) got += r;
    return got;
}

int main(void)
{
    connectx_function connect_x = (connectx_function)dlsym(RTLD_DEFAULT, "connectx");
    disconnectx_function disconnect_x = (disconnectx_function)dlsym(RTLD_DEFAULT, "disconnectx");
    printf("found %d %d\n", connect_x != NULL, disconnect_x != NULL);
    if (!connect_x || !disconnect_x) return 1;

    struct sockaddr_in server, from, peer;
    int waiting = listener(&server);
    struct ends ends = {0, NULL, 0, (struct sockaddr *)&server, sizeof(server)};
    uint32_t id = 77;
    int s = socket(AF_INET, SOCK_STREAM, 0);
    int r = connect_x(s, &ends, 0, 0, NULL, 0, NULL, &id);
    socklen_t length = sizeof(peer);
    int other = accept(waiting, (struct sockaddr *)&peer, &length);
    write(s, "plain", 5);
    char text[64] = {0};
    printf("plain %d id changed %d read %d %s\n", r, id != 77, all(other, text, 5), text);
    printf("disconnect %d\n", disconnect_x(s, 0, 0));
    printf("end %d\n", (int)read(other, text, 1));
    close(other);
    close(s);

    memset(&from, 0, sizeof(from));
    from.sin_len = sizeof(from);
    from.sin_family = AF_INET;
    from.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    ends.source = (struct sockaddr *)&from;
    ends.source_length = sizeof(from);
    struct iovec parts[2] = {{"first ", 6}, {"second", 6}};
    size_t guard[2] = {99, 1234};
    s = socket(AF_INET, SOCK_STREAM, 0);
    r = connect_x(s, &ends, 0, 0, parts, 2, &guard[0], NULL);
    other = accept(waiting, (struct sockaddr *)&peer, &length);
    memset(text, 0, sizeof(text));
    int got = all(other, text, 12);
    printf("data %d sent %d beside %d read %d %s from %s\n", r, (int)guard[0], (int)guard[1], got, text,
           inet_ntoa(peer.sin_addr));
    close(other);
    close(s);
    close(waiting);

    ends.source = NULL;
    ends.source_length = 0;
    s = socket(AF_INET, SOCK_STREAM, 0);
    r = connect_x(s, &ends, 0, 0, NULL, 0, NULL, NULL);
    printf("nobody %d refused %d\n", r, errno == ECONNREFUSED);
    close(s);
    s = socket(AF_INET, SOCK_STREAM, 0);
    errno = 0;
    r = connect_x(s, NULL, 0, 0, NULL, 0, NULL, NULL);
    printf("no ends %d %s\n", r, strerror(errno));
    close(s);
    errno = 0;
    r = connect_x(-1, &ends, 0, 0, NULL, 0, NULL, NULL);
    printf("no socket %d %s\n", r, strerror(errno));
    return 0;
}
