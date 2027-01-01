#include "bridge.h"
#include "longtail.h"
#include "../host.h"
#include "../log.h"

#include <arpa/inet.h>
#include <errno.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <net/if_dl.h>
#include <net/if_var.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/ip6.h>
#include <pthread.h>
#include <rpc/rpc.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/uio.h>
#include <unistd.h>

#pragma clang diagnostic ignored "-Wdeprecated-declarations"

enum {
    G_ADDRINFO_SIZE = 32,
    G_MSGHDR_SIZE = 28,
    G_HOSTENT_SIZE = 20,
};

static pthread_mutex_t database_lock = PTHREAD_MUTEX_INITIALIZER;

static int fail(struct gcall *c, int result)
{
    if (result < 0) guest_set_errno(errno);
    R32(c, (uint32_t)result);
    return result;
}

static int numeric_host(const char *host)
{
    struct in6_addr v6;
    struct in_addr v4;
    return inet_pton(AF_INET, host, &v4) == 1 || inet_pton(AF_INET6, host, &v6) == 1;
}

int s32_host_is_loopback(const char *host)
{
    if (!host) return 0;
    if (!strcasecmp(host, "localhost") || !strcasecmp(host, "localhost.")) return 1;
    struct in_addr v4;
    struct in6_addr v6;
    char bare[64];
    size_t n = strlen(host);
    if (n >= 2 && host[0] == '[' && host[n - 1] == ']' && n - 2 < sizeof(bare)) {
        memcpy(bare, host + 1, n - 2);
        bare[n - 2] = 0;
        host = bare;
    }
    if (inet_pton(AF_INET, host, &v4) == 1) return ntohl(v4.s_addr) >> 24 == 127;
    if (inet_pton(AF_INET6, host, &v6) == 1) return IN6_IS_ADDR_LOOPBACK(&v6) || (IN6_IS_ADDR_V4MAPPED(&v6) && v6.s6_addr[12] == 127);
    return 0;
}

int s32_host_resolvable(const char *host)
{
    return !s32_network_disabled() || !host || numeric_host(host) || s32_host_is_loopback(host);
}

/* An interface, "1" for the newest tunnel or "0". A program that uses the C library alone has no settings, so that it stays without
   the frameworks. */
static const char *wanted_vpn(void)
{
    static _Atomic int setting = -1;
    const char *text = getenv("S32_VPN");
    if (text && *text) return text;
    if (setting < 0 && s32_host) setting = s32_host->saved_setting("PlayOverVPN", 0) != 0;
    return setting > 0 ? "1" : "0";
}

/* Most VPNs make a point-to-point interface, some, such as ZeroTier, an Ethernet called feth. */
static int is_tunnel(const struct ifaddrs *i)
{
    return !(i->ifa_flags & IFF_LOOPBACK) && ((i->ifa_flags & IFF_POINTOPOINT) || !strncmp(i->ifa_name, "feth", 4));
}

/* The tunnel that a program is to take for the Mac's network, if that is asked for and one with an IPv4 address is up */
int s32_vpn(char name[IFNAMSIZ])
{
    const char *wanted = wanted_vpn();
    struct ifaddrs *all;
    unsigned newest = 0;
    if (!strcmp(wanted, "0") || getifaddrs(&all) != 0) return 0;
    for (struct ifaddrs *i = all; i; i = i->ifa_next) {
        if (!i->ifa_addr || i->ifa_addr->sa_family != AF_INET || !(i->ifa_flags & IFF_UP)) continue;
        if (strcmp(wanted, "1") ? strcmp(wanted, i->ifa_name) != 0 : !is_tunnel(i)) continue;
        unsigned index = if_nametoindex(i->ifa_name);
        if (index > newest) newest = index, strlcpy(name, i->ifa_name, IFNAMSIZ);
    }
    freeifaddrs(all);
    return newest != 0;
}

/* macOS can hold back a lookup of this Mac's own name until someone allows the local network, and games ask at start. */
struct hostent *s32_own_host(const char *host)
{
    enum { MOST = 16 };
    static __thread char name[256];
    static __thread struct in_addr found[MOST];
    static __thread char *addresses[MOST + 1], *aliases[1];
    static __thread struct hostent own;
    struct ifaddrs *all;
    char tunnel[IFNAMSIZ];
    if (!host || !*host || gethostname(name, sizeof(name)) != 0) return NULL;
    name[sizeof(name) - 1] = 0;
    if (strcasecmp(host, name) || getifaddrs(&all) != 0) return NULL;
    int n = 0, vpn = s32_vpn(tunnel);
    for (struct ifaddrs *i = all; i && n < MOST; i = i->ifa_next) {
        if (!i->ifa_addr || i->ifa_addr->sa_family != AF_INET) continue;
        if (vpn ? strcmp(i->ifa_name, tunnel) != 0
                : !(i->ifa_flags & IFF_UP) || !(i->ifa_flags & IFF_MULTICAST) || (i->ifa_flags & IFF_POINTOPOINT)) continue;
        found[n] = ((struct sockaddr_in *)(void *)i->ifa_addr)->sin_addr;
        addresses[n] = (char *)&found[n];
        ++n;
    }
    freeifaddrs(all);
    addresses[n] = NULL;
    own = (struct hostent){name, aliases, AF_INET, sizeof(struct in_addr), addresses};
    return n ? &own : NULL;
}

static uint32_t string_list_size(char **list, uint32_t *count)
{
    uint32_t bytes = 0, n = 0;
    while (list && list[n]) bytes += (uint32_t)strlen(list[n++]) + 1;
    *count = n;
    return bytes;
}

static uint32_t copy_strings(char **list, uint32_t n, uint32_t vector, uint32_t cursor)
{
    for (uint32_t k = 0; k < n; ++k) {
        size_t length = strlen(list[k]) + 1;
        memcpy(g2h(cursor), list[k], length);
        gw32(vector + 4 * k, cursor);
        cursor += (uint32_t)length;
    }
    gw32(vector + 4 * n, 0);
    return cursor;
}

static uint32_t build_hostent(const struct hostent *h)
{
    if (!h) return 0;
    uint32_t aliases, addresses = 0;
    uint32_t strings = string_list_size(h->h_aliases, &aliases) + (uint32_t)strlen(h->h_name) + 1;
    while (h->h_addr_list && h->h_addr_list[addresses]) ++addresses;
    uint32_t size = G_HOSTENT_SIZE + 4 * (aliases + 1) + 4 * (addresses + 1) + (uint32_t)h->h_length * addresses + strings;
    uint32_t block = gcalloc(1, size);
    uint32_t alias_vector = block + G_HOSTENT_SIZE, address_vector = alias_vector + 4 * (aliases + 1);
    uint32_t cursor = address_vector + 4 * (addresses + 1);
    for (uint32_t k = 0; k < addresses; ++k) {
        memcpy(g2h(cursor), h->h_addr_list[k], (size_t)h->h_length);
        gw32(address_vector + 4 * k, cursor);
        cursor += (uint32_t)h->h_length;
    }
    gw32(address_vector + 4 * addresses, 0);
    size_t name = strlen(h->h_name) + 1;
    memcpy(g2h(cursor), h->h_name, name);
    gw32(block, cursor);
    cursor += (uint32_t)name;
    copy_strings(h->h_aliases, aliases, alias_vector, cursor);
    gw32(block + 4, alias_vector);
    gw32(block + 8, (uint32_t)h->h_addrtype);
    gw32(block + 12, (uint32_t)h->h_length);
    gw32(block + 16, address_vector);
    return block;
}

static uint32_t per_thread(uint32_t *slot, uint32_t fresh)
{
    if (*slot) gfree(*slot);
    *slot = fresh;
    return fresh;
}

static uint32_t named_entry(const char *name, char **aliases, const uint32_t *tail, uint32_t tail_words, int name_first)
{
    uint32_t alias_count;
    uint32_t strings = string_list_size(aliases, &alias_count) + (uint32_t)strlen(name) + 1;
    uint32_t head = 4 * (2 + tail_words);
    uint32_t block = gcalloc(1, head + 4 * (alias_count + 1) + strings);
    uint32_t vector = block + head, cursor = vector + 4 * (alias_count + 1);
    size_t length = strlen(name) + 1;
    memcpy(g2h(cursor), name, length);
    gw32(block, cursor);
    cursor += (uint32_t)length;
    copy_strings(aliases, alias_count, vector, cursor);
    gw32(block + 4, vector);
    for (uint32_t k = 0; k < tail_words; ++k) gw32(block + 8 + 4 * k, tail[k]);
    (void)name_first;
    return block;
}

static uint32_t guest_netent(const struct netent *n)
{
    if (!n) return 0;
    uint32_t tail[2] = {(uint32_t)n->n_addrtype, n->n_net};
    return named_entry(n->n_name, n->n_aliases, tail, 2, 1);
}

static uint32_t guest_protoent(const struct protoent *p)
{
    if (!p) return 0;
    uint32_t tail[1] = {(uint32_t)p->p_proto};
    return named_entry(p->p_name, p->p_aliases, tail, 1, 1);
}

static uint32_t guest_rpcent(const struct rpcent *r)
{
    if (!r) return 0;
    uint32_t tail[1] = {(uint32_t)r->r_number};
    return named_entry(r->r_name, r->r_aliases, tail, 1, 1);
}

static uint32_t guest_servent(const struct servent *s)
{
    if (!s) return 0;
    uint32_t tail[2] = {(uint32_t)s->s_port, 0};
    uint32_t block = named_entry(s->s_name, s->s_aliases, tail, 2, 1);
    gw32(block + 12, gstrdup(s->s_proto ? s->s_proto : ""));
    return block;
}

static void free_servent(uint32_t block)
{
    if (block && gr32(block + 12)) gfree(gr32(block + 12));
}

#define DATABASE(kind, call, convert)                                \
    BRIDGE(b_##kind)                                                 \
    {                                                                \
        static __thread uint32_t previous;                           \
        pthread_mutex_lock(&database_lock);                          \
        uint32_t result = convert(call);                             \
        pthread_mutex_unlock(&database_lock);                        \
        R32(c, per_thread(&previous, result));                       \
    }

DATABASE(getnetbyname, AS(c, 0) ? getnetbyname(AS(c, 0)) : NULL, guest_netent)
DATABASE(getnetbyaddr, getnetbyaddr(A(c, 0), (int)A(c, 1)), guest_netent)
DATABASE(getnetent, getnetent(), guest_netent)
DATABASE(getprotobyname, AS(c, 0) ? getprotobyname(AS(c, 0)) : NULL, guest_protoent)
DATABASE(getprotobynumber, getprotobynumber((int)A(c, 0)), guest_protoent)
DATABASE(getprotoent, getprotoent(), guest_protoent)
DATABASE(getrpcbyname, AS(c, 0) ? getrpcbyname((char *)AS(c, 0)) : NULL, guest_rpcent)
DATABASE(getrpcbynumber, getrpcbynumber((int)A(c, 0)), guest_rpcent)
DATABASE(getrpcent, getrpcent(), guest_rpcent)

static void servent_bridge(struct gcall *c, struct servent *(*lookup)(struct gcall *))
{
    static __thread uint32_t previous;
    pthread_mutex_lock(&database_lock);
    uint32_t result = guest_servent(lookup(c));
    pthread_mutex_unlock(&database_lock);
    free_servent(previous);
    R32(c, per_thread(&previous, result));
}

static struct servent *by_name(struct gcall *c) { return AS(c, 0) ? getservbyname(AS(c, 0), AS(c, 1)) : NULL; }
static struct servent *by_port(struct gcall *c) { return getservbyport((int)A(c, 0), AS(c, 1)); }
static struct servent *next_service(struct gcall *c) { (void)c; return getservent(); }

BRIDGE(b_getservbyname) { servent_bridge(c, by_name); }
BRIDGE(b_getservbyport) { servent_bridge(c, by_port); }
BRIDGE(b_getservent) { servent_bridge(c, next_service); }

BRIDGE(b_gethostent)
{
    static __thread uint32_t previous;
    pthread_mutex_lock(&database_lock);
    uint32_t result = build_hostent(gethostent());
    pthread_mutex_unlock(&database_lock);
    R32(c, per_thread(&previous, result));
}

BRIDGE(b_gethostbyname2)
{
    static __thread uint32_t previous;
    const char *name = AS(c, 0);
    struct hostent *own = A(c, 1) == AF_INET ? s32_own_host(name) : NULL;
    if (!own && (!name || !s32_host_resolvable(name))) {
        R32(c, per_thread(&previous, 0));
        return;
    }
    pthread_mutex_lock(&database_lock);
    uint32_t result = build_hostent(own ? own : gethostbyname2(name, (int)A(c, 1)));
    pthread_mutex_unlock(&database_lock);
    R32(c, per_thread(&previous, result));
}

BRIDGE(b_getipnodebyname)
{
    const char *name = AS(c, 0);
    int error = HOST_NOT_FOUND;
    struct hostent *h = name && s32_host_resolvable(name) ? getipnodebyname(name, (int)A(c, 1), (int)A(c, 2), &error) : NULL;
    if (A(c, 3)) gw32(A(c, 3), h ? 0 : (uint32_t)error);
    R32(c, build_hostent(h));
    if (h) freehostent(h);
}

int s32_address_is_loopback(const void *address, int family)
{
    if (family == AF_INET) return (ntohl(((const struct in_addr *)address)->s_addr) >> 24) == 127;
    if (family == AF_INET6) return IN6_IS_ADDR_LOOPBACK((const struct in6_addr *)address);
    return 0;
}

BRIDGE(b_getipnodebyaddr)
{
    int error = HOST_NOT_FOUND;
    const void *address = AP(c, 0);
    int family = (int)A(c, 2);
    struct hostent *h = NULL;
    if (address && (!s32_network_disabled() || s32_address_is_loopback(address, family)))
        h = getipnodebyaddr(address, A(c, 1), family, &error);
    if (A(c, 3)) gw32(A(c, 3), h ? 0 : (uint32_t)error);
    R32(c, build_hostent(h));
    if (h) freehostent(h);
}

BRIDGE(b_freehostent)
{
    if (A(c, 0)) gfree(A(c, 0));
}

BRIDGE(b_herror)
{
    fflush(stdout);
    herror(AS(c, 0));
}

static uint32_t guest_addrinfo(const struct addrinfo *a)
{
    uint32_t head = 0, tail = 0;
    for (; a; a = a->ai_next) {
        size_t name = a->ai_canonname ? strlen(a->ai_canonname) + 1 : 0;
        uint32_t node = gcalloc(1, G_ADDRINFO_SIZE + a->ai_addrlen + (uint32_t)name);
        gw32(node, (uint32_t)a->ai_flags);
        gw32(node + 4, (uint32_t)a->ai_family);
        gw32(node + 8, (uint32_t)a->ai_socktype);
        gw32(node + 12, (uint32_t)a->ai_protocol);
        gw32(node + 16, a->ai_addrlen);
        if (a->ai_addr && a->ai_addrlen) {
            memcpy(g2h(node + G_ADDRINFO_SIZE), a->ai_addr, a->ai_addrlen);
            gw32(node + 24, node + G_ADDRINFO_SIZE);
        }
        if (name) {
            memcpy(g2h(node + G_ADDRINFO_SIZE + a->ai_addrlen), a->ai_canonname, name);
            gw32(node + 20, node + G_ADDRINFO_SIZE + a->ai_addrlen);
        }
        if (tail) gw32(tail + 28, node);
        else head = node;
        tail = node;
    }
    return head;
}

BRIDGE(b_getaddrinfo)
{
    const char *node = AS(c, 0), *service = AS(c, 1);
    struct addrinfo hints, *hp = NULL, *result = NULL;
    if (A(c, 2)) {
        memset(&hints, 0, sizeof(hints));
        hints.ai_flags = (int)gr32(A(c, 2));
        hints.ai_family = (int)gr32(A(c, 2) + 4);
        hints.ai_socktype = (int)gr32(A(c, 2) + 8);
        hints.ai_protocol = (int)gr32(A(c, 2) + 12);
        hp = &hints;
    }
    if (node && !s32_host_resolvable(node)) {
        if (A(c, 3)) gw32(A(c, 3), 0);
        R32(c, EAI_NONAME);
        return;
    }
    int r = getaddrinfo(node, service, hp, &result);
    if (r == EAI_SYSTEM) guest_set_errno(errno);
    if (A(c, 3)) gw32(A(c, 3), r ? 0 : guest_addrinfo(result));
    if (result) freeaddrinfo(result);
    R32(c, (uint32_t)r);
}

BRIDGE(b_freeaddrinfo)
{
    for (uint32_t node = A(c, 0); node;) {
        uint32_t next = gr32(node + 28);
        gfree(node);
        node = next;
    }
}

static int loopback_sockaddr(const struct sockaddr *a, socklen_t length)
{
    return s32_sockaddr_is_loopback(a, length);
}

BRIDGE(b_getnameinfo)
{
    const struct sockaddr *address = AP(c, 0);
    socklen_t length = A(c, 1);
    int flags = (int)A(c, 6);
    if (address && s32_network_disabled() && !loopback_sockaddr(address, length)) {
        if (flags & NI_NAMEREQD) {
            R32(c, EAI_NONAME);
            return;
        }
        flags |= NI_NUMERICHOST;
    }
    int r = getnameinfo(address, length, AP(c, 2), A(c, 3), AP(c, 4), A(c, 5), flags);
    if (r == EAI_SYSTEM) guest_set_errno(errno);
    R32(c, (uint32_t)r);
}

BRIDGE(b_getnetgrent)
{
    static __thread uint32_t copies[3];
    char *host = NULL, *user = NULL, *domain = NULL;
    pthread_mutex_lock(&database_lock);
    int r = getnetgrent(&host, &user, &domain);
    char *values[3] = {host, user, domain};
    for (int k = 0; k < 3; ++k) {
        if (copies[k]) gfree(copies[k]);
        copies[k] = r && values[k] ? gstrdup(values[k]) : 0;
        if (A(c, (unsigned)k)) gw32(A(c, (unsigned)k), copies[k]);
    }
    pthread_mutex_unlock(&database_lock);
    R32(c, (uint32_t)r);
}

static void remote_command(struct gcall *c, int family)
{
    uint32_t host_cell = A(c, 0);
    char *host = host_cell ? gp(gr32(host_cell)) : NULL;
    if (!host || !s32_host_resolvable(host)) {
        guest_set_errno(s32_network_disabled() ? ENETUNREACH : EINVAL);
        R32(c, (uint32_t)-1);
        return;
    }
    static __thread uint32_t official;
    int second = -1;
    int point = bridge_cancel_point_begin();
    int r = family ? rcmd_af(&host, (int)A(c, 1), AS(c, 2), AS(c, 3), AS(c, 4), A(c, 5) ? &second : NULL, family)
                   : rcmd(&host, (int)A(c, 1), AS(c, 2), AS(c, 3), AS(c, 4), A(c, 5) ? &second : NULL);
    bridge_cancel_point_end(point);
    if (r >= 0 && host && !h_in_guest(host)) {
        if (official) gfree(official);
        official = gstrdup(host);
        gw32(host_cell, official);
    }
    if (r >= 0 && A(c, 5)) gw32(A(c, 5), (uint32_t)second);
    fail(c, r);
}

BRIDGE(b_rcmd) { remote_command(c, 0); }
BRIDGE(b_rcmd_af) { remote_command(c, (int)A(c, 6) ? (int)A(c, 6) : AF_UNSPEC); }
BRIDGE(b_bindresvport_sa) { fail(c, bindresvport_sa((int)A(c, 0), AP(c, 1))); }

static uint32_t guest_pointer(const void *p) { return p && h_in_guest(p) ? h2g(p) : 0; }

enum { G_IPV6_HOPOPTS = 22, G_IPV6_DSTOPTS = 23, G_IPV6_3542HOPOPTS = 49, G_IPV6_3542DSTOPTS = 50, CMSG_HEADER = 12 };

static int is_option_type(uint32_t type)
{
    return type == G_IPV6_HOPOPTS || type == G_IPV6_DSTOPTS || type == G_IPV6_3542HOPOPTS || type == G_IPV6_3542DSTOPTS;
}

static int option_header(uint32_t cmsg)
{
    return cmsg && gr32(cmsg + 4) == IPPROTO_IPV6 && is_option_type(gr32(cmsg + 8));
}

static void option_pad(uint32_t at, uint32_t n)
{
    if (n == 1) gw8(at, 0);
    if (n > 1) {
        gw8(at, 1);
        gw8(at + 1, (uint8_t)(n - 2));
        memset(g2h(at + 2), 0, n - 2);
    }
}

static uint32_t option_reserve(uint32_t cmsg, uint32_t length, int multx, int plusy)
{
    if (!option_header(cmsg) || (multx != 1 && multx != 2 && multx != 4 && multx != 8) || plusy < 0 || plusy > 7)
        return 0;
    uint32_t data = cmsg + CMSG_HEADER;
    uint32_t used = gr32(cmsg) - CMSG_HEADER;
    if (!used) {
        gw8(data, 0);
        gw8(data + 1, 0);
        used = 2;
    }
    uint32_t pad = ((uint32_t)plusy - used % (uint32_t)multx + (uint32_t)multx) % (uint32_t)multx;
    option_pad(data + used, pad);
    used += pad;
    uint32_t option = data + used;
    used += length;
    uint32_t tail = (8 - used % 8) % 8;
    option_pad(data + used, tail);
    used += tail;
    gw8(data + 1, (uint8_t)(used / 8 - 1));
    gw32(cmsg, CMSG_HEADER + used);
    return option;
}

BRIDGE(b_inet6_option_init)
{
    uint32_t buffer = A(c, 0), type = A(c, 2);
    if (!buffer || !A(c, 1) || !is_option_type(type)) {
        R32(c, (uint32_t)-1);
        return;
    }
    gw32(buffer, CMSG_HEADER);
    gw32(buffer + 4, IPPROTO_IPV6);
    gw32(buffer + 8, type);
    gw32(A(c, 1), buffer);
    R32(c, 0);
}

BRIDGE(b_inet6_option_append)
{
    uint32_t typep = A(c, 1);
    if (!typep) {
        R32(c, (uint32_t)-1);
        return;
    }
    uint32_t length = gr8(typep) == 0 ? 1 : (uint32_t)gr8(typep + 1) + 2;
    uint32_t option = option_reserve(A(c, 0), length, (int)A(c, 2), (int)A(c, 3));
    if (!option) {
        R32(c, (uint32_t)-1);
        return;
    }
    memmove(g2h(option), g2h(typep), length);
    R32(c, 0);
}

BRIDGE(b_inet6_option_alloc)
{
    int32_t length = (int32_t)A(c, 1);
    R32(c, length > 0 && length < 256 ? option_reserve(A(c, 0), (uint32_t)length, (int)A(c, 2), (int)A(c, 3)) : 0);
}

static void option_walk(struct gcall *c, int find)
{
    uint32_t cmsg = A(c, 0), cell = A(c, 1);
    if (!option_header(cmsg) || !cell || gr32(cmsg) < CMSG_HEADER + 8) {
        R32(c, (uint32_t)-1);
        return;
    }
    uint32_t data = cmsg + CMSG_HEADER, end = data + ((uint32_t)gr8(data + 1) + 1) * 8;
    uint32_t at = gr32(cell);
    if (!at) at = data + 2;
    else if (at >= data + 2 && at < end) at += gr8(at) == 0 ? 1 : (uint32_t)gr8(at + 1) + 2;
    else {
        R32(c, (uint32_t)-1);
        return;
    }
    while (at < end) {
        uint8_t type = gr8(at);
        if (type != 0 && type != 1 && (!find || type == (uint8_t)A(c, 2))) {
            gw32(cell, at);
            R32(c, 0);
            return;
        }
        at += type == 0 ? 1 : (uint32_t)gr8(at + 1) + 2;
    }
    gw32(cell, 0);
    R32(c, (uint32_t)-1);
}

BRIDGE(b_inet6_option_next) { option_walk(c, 0); }
BRIDGE(b_inet6_option_find) { option_walk(c, 1); }

BRIDGE(b_inet6_opt_append)
{
    void *data = NULL;
    int r = inet6_opt_append(AP(c, 0), A(c, 1), (int)A(c, 2), (uint8_t)A(c, 3), A(c, 4), (uint8_t)A(c, 5),
                             A(c, 6) ? &data : NULL);
    if (r >= 0 && A(c, 6)) gw32(A(c, 6), guest_pointer(data));
    R32(c, (uint32_t)r);
}

BRIDGE(b_inet6_opt_next)
{
    void *data = NULL;
    socklen_t length = 0;
    uint8_t type = 0;
    int r = inet6_opt_next(AP(c, 0), A(c, 1), (int)A(c, 2), &type, &length, &data);
    if (r >= 0) {
        if (A(c, 3)) gw8(A(c, 3), type);
        if (A(c, 4)) gw32(A(c, 4), length);
        if (A(c, 5)) gw32(A(c, 5), guest_pointer(data));
    }
    R32(c, (uint32_t)r);
}

BRIDGE(b_inet6_opt_find)
{
    void *data = NULL;
    socklen_t length = 0;
    int r = inet6_opt_find(AP(c, 0), A(c, 1), (int)A(c, 2), (uint8_t)A(c, 3), &length, &data);
    if (r >= 0) {
        if (A(c, 4)) gw32(A(c, 4), length);
        if (A(c, 5)) gw32(A(c, 5), guest_pointer(data));
    }
    R32(c, (uint32_t)r);
}

BRIDGE(b_inet6_rth_init) { R32(c, guest_pointer(inet6_rth_init(AP(c, 0), A(c, 1), (int)A(c, 2), (int)A(c, 3)))); }
BRIDGE(b_inet6_rth_add) { R32(c, (uint32_t)inet6_rth_add(AP(c, 0), AP(c, 1))); }
BRIDGE(b_inet6_rth_getaddr) { R32(c, guest_pointer(inet6_rth_getaddr(AP(c, 0), (int)A(c, 1)))); }
BRIDGE(b_inet6_rthdr_init) { R32(c, guest_pointer(inet6_rthdr_init(AP(c, 0), (int)A(c, 1)))); }
BRIDGE(b_inet6_rthdr_add) { R32(c, (uint32_t)inet6_rthdr_add(AP(c, 0), AP(c, 1), A(c, 2))); }
BRIDGE(b_inet6_rthdr_getaddr) { R32(c, guest_pointer(inet6_rthdr_getaddr(AP(c, 0), (int)A(c, 1)))); }

static struct iovec *message_iovecs(uint32_t vector, int count)
{
    if (count <= 0) return NULL;
    struct iovec *v = calloc((size_t)count, sizeof(*v));
    for (int k = 0; k < count; ++k) {
        v[k].iov_base = gp(gr32(vector + 8 * (uint32_t)k));
        v[k].iov_len = gr32(vector + 8 * (uint32_t)k + 4);
    }
    return v;
}

static void host_message(uint32_t g, struct msghdr *m)
{
    memset(m, 0, sizeof(*m));
    m->msg_name = gp(gr32(g));
    m->msg_namelen = gr32(g + 4);
    m->msg_iovlen = (int)gr32(g + 12);
    m->msg_iov = message_iovecs(gr32(g + 8), m->msg_iovlen);
    m->msg_control = gp(gr32(g + 16));
    m->msg_controllen = gr32(g + 20);
    m->msg_flags = (int)gr32(g + 24);
}

static socklen_t timestamps_to_guest(uint8_t *control, socklen_t length)
{
    socklen_t in = 0, out = 0;
    while (in + sizeof(struct cmsghdr) <= length) {
        struct cmsghdr h;
        memcpy(&h, control + in, sizeof(h));
        if (h.cmsg_len < sizeof(h) || in + h.cmsg_len > length) break;
        socklen_t next = in + ((h.cmsg_len + 3) & ~3u);
        if (h.cmsg_level == SOL_SOCKET && h.cmsg_type == SCM_TIMESTAMP && h.cmsg_len >= sizeof(h) + sizeof(struct timeval)) {
            struct timeval t;
            memcpy(&t, control + in + sizeof(h), sizeof(t));
            int32_t g[2] = {(int32_t)t.tv_sec, (int32_t)t.tv_usec};
            h.cmsg_len = sizeof(h) + 8;
            memmove(control + out, &h, sizeof(h));
            memcpy(control + out + sizeof(h), g, 8);
            out += sizeof(h) + 8;
        } else {
            memmove(control + out, control + in, h.cmsg_len);
            out += (h.cmsg_len + 3) & ~3u;
        }
        in = next;
    }
    return out < length ? out : length;
}

BRIDGE(b_recvmsg)
{
    uint32_t g = A(c, 1);
    if (!g) {
        guest_set_errno(EFAULT);
        R32(c, (uint32_t)-1);
        return;
    }
    struct msghdr m;
    host_message(g, &m);
    int point = bridge_cancel_point_begin();
    ssize_t r = recvmsg((int)A(c, 0), &m, (int)A(c, 2));
    bridge_cancel_point_end(point);
    int saved = errno;
    if (r >= 0) {
        gw32(g + 4, m.msg_namelen);
        if (m.msg_control) gw32(g + 20, timestamps_to_guest(m.msg_control, m.msg_controllen));
        gw32(g + 24, (uint32_t)m.msg_flags);
    }
    free(m.msg_iov);
    errno = saved;
    fail(c, (int)r);
}

BRIDGE(b_sendmsg)
{
    uint32_t g = A(c, 1);
    if (!g) {
        guest_set_errno(EFAULT);
        R32(c, (uint32_t)-1);
        return;
    }
    struct msghdr m;
    host_message(g, &m);
    if (m.msg_name && s32_network_disabled() && !s32_sockaddr_is_loopback(m.msg_name, m.msg_namelen)) {
        free(m.msg_iov);
        guest_set_errno(ENETUNREACH);
        R32(c, (uint32_t)-1);
        return;
    }
    int point = bridge_cancel_point_begin();
    ssize_t r = sendmsg((int)A(c, 0), &m, (int)A(c, 2));
    bridge_cancel_point_end(point);
    int saved = errno;
    free(m.msg_iov);
    errno = saved;
    fail(c, (int)r);
}

BRIDGE(b_connectx)
{
    uint32_t g = A(c, 1);
    sa_endpoints_t ends;
    if (g) {
        ends.sae_srcif = gr32(g);
        ends.sae_srcaddr = gp(gr32(g + 4));
        ends.sae_srcaddrlen = gr32(g + 8);
        ends.sae_dstaddr = gp(gr32(g + 12));
        ends.sae_dstaddrlen = gr32(g + 16);
        if (s32_network_disabled() && !s32_sockaddr_is_loopback(ends.sae_dstaddr, ends.sae_dstaddrlen)) {
            guest_set_errno(EACCES);
            R32(c, (uint32_t)-1);
            return;
        }
    }
    struct iovec *v = A(c, 4) ? message_iovecs(A(c, 4), (int)A(c, 5)) : NULL;
    size_t sent = 0;
    sae_connid_t id = 0;
    int r = connectx((int)A(c, 0), g ? &ends : NULL, A(c, 2), A(c, 3), v, A(c, 5), A(c, 6) ? &sent : NULL,
                     A(c, 7) ? &id : NULL);
    int saved = errno;
    free(v);
    if (A(c, 6)) gw32(A(c, 6), (uint32_t)sent);
    if (A(c, 7) && !r) gw32(A(c, 7), id);
    errno = saved;
    fail(c, r);
}

static uint32_t sockaddr_bytes(const struct sockaddr *a)
{
    if (!a) return 0;
    uint32_t n = a->sa_len ? a->sa_len : sizeof(struct sockaddr);
    return (n + 3) & ~3u;
}

BRIDGE(b_getifaddrs)
{
    struct ifaddrs *list = NULL;
    if (getifaddrs(&list) != 0) {
        fail(c, -1);
        return;
    }
    uint32_t total = 0;
    for (struct ifaddrs *i = list; i; i = i->ifa_next) {
        total += 28 + (((uint32_t)strlen(i->ifa_name) + 4) & ~3u);
        total += sockaddr_bytes(i->ifa_addr) + sockaddr_bytes(i->ifa_netmask) + sockaddr_bytes(i->ifa_dstaddr);
        if (i->ifa_data && i->ifa_addr && i->ifa_addr->sa_family == AF_LINK) total += sizeof(struct if_data);
    }
    uint32_t block = gcalloc(1, total ? total : 4);
    if (!block) {
        freeifaddrs(list);
        guest_set_errno(ENOMEM);
        R32(c, (uint32_t)-1);
        return;
    }
    uint32_t at = block, previous = 0;
    for (struct ifaddrs *i = list; i; i = i->ifa_next) {
        uint32_t node = at;
        at += 28;
        if (previous) gw32(previous, node);
        previous = node;
        uint32_t name_length = (uint32_t)strlen(i->ifa_name) + 1;
        memcpy(g2h(at), i->ifa_name, name_length);
        gw32(node + 4, at);
        at += (name_length + 3) & ~3u;
        gw32(node + 8, i->ifa_flags);
        const struct sockaddr *addresses[3] = {i->ifa_addr, i->ifa_netmask, i->ifa_dstaddr};
        for (int k = 0; k < 3; ++k) {
            uint32_t n = sockaddr_bytes(addresses[k]);
            if (!n) continue;
            memcpy(g2h(at), addresses[k], addresses[k]->sa_len ? addresses[k]->sa_len : sizeof(struct sockaddr));
            gw32(node + 12 + 4 * (uint32_t)k, at);
            at += n;
        }
        if (i->ifa_data && i->ifa_addr && i->ifa_addr->sa_family == AF_LINK) {
            memcpy(g2h(at), i->ifa_data, sizeof(struct if_data));
            gw32(node + 24, at);
            at += sizeof(struct if_data);
        }
    }
    freeifaddrs(list);
    gw32(A(c, 0), total ? block : 0);
    if (!total) gfree(block);
    R32(c, 0);
}

BRIDGE(b_freeifaddrs)
{
    if (A(c, 0)) gfree(A(c, 0));
}

static const struct bridge_def defs[] = {
    BFN("_getaddrinfo", b_getaddrinfo),
    BFN("_getifaddrs", b_getifaddrs),
    BFN("_freeifaddrs", b_freeifaddrs),
    BFN("_freeaddrinfo", b_freeaddrinfo),
    BFN("_getnameinfo", b_getnameinfo),
    BFN("_gethostbyname2", b_gethostbyname2),
    BFN("_gethostent", b_gethostent),
    BFN("_getipnodebyname", b_getipnodebyname),
    BFN("_getipnodebyaddr", b_getipnodebyaddr),
    BFN("_freehostent", b_freehostent),
    BFN("_herror", b_herror),
    BFN("_getnetbyname", b_getnetbyname),
    BFN("_getnetbyaddr", b_getnetbyaddr),
    BFN("_getnetent", b_getnetent),
    BFN("_getnetgrent", b_getnetgrent),
    BFN("_getprotobyname", b_getprotobyname),
    BFN("_getprotobynumber", b_getprotobynumber),
    BFN("_getprotoent", b_getprotoent),
    BFN("_getrpcbyname", b_getrpcbyname),
    BFN("_getrpcbynumber", b_getrpcbynumber),
    BFN("_getrpcent", b_getrpcent),
    BFN("_getservbyname", b_getservbyname),
    BFN("_getservbyport", b_getservbyport),
    BFN("_getservent", b_getservent),
    BFN("_rcmd", b_rcmd),
    BFN("_rcmd_af", b_rcmd_af),
    BFN("_bindresvport_sa", b_bindresvport_sa),
    BFN("_inet6_option_init", b_inet6_option_init),
    BFN("_inet6_option_alloc", b_inet6_option_alloc),
    BFN("_inet6_option_append", b_inet6_option_append),
    BFN("_inet6_option_next", b_inet6_option_next),
    BFN("_inet6_option_find", b_inet6_option_find),
    BFN("_inet6_opt_append", b_inet6_opt_append),
    BFN("_inet6_opt_next", b_inet6_opt_next),
    BFN("_inet6_opt_find", b_inet6_opt_find),
    BFN("_inet6_rth_init", b_inet6_rth_init),
    BFN("_inet6_rth_add", b_inet6_rth_add),
    BFN("_inet6_rth_getaddr", b_inet6_rth_getaddr),
    BFN("_inet6_rthdr_init", b_inet6_rthdr_init),
    BFN("_inet6_rthdr_add", b_inet6_rthdr_add),
    BFN("_inet6_rthdr_getaddr", b_inet6_rthdr_getaddr),
    BFN("_recvmsg", b_recvmsg),
    BFN("_sendmsg", b_sendmsg),
    BFN("_connectx", b_connectx),
};

void bridge_net_more_register(void)
{
    bridge_register(defs, sizeof(defs) / sizeof(defs[0]));
}
