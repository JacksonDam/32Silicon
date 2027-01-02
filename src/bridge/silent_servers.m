/* Old programs ask servers that are gone, and some of those don't refuse but drop every packet, so that the program waits for the
   whole timeout at each start (Doom 3: 15 s of black picture). A server that never answers is remembered, and in the next start
   its requests time out after a moment. Any answer makes it a normal server again. */
#include "bridge.h"
#include "longtail.h"
#include "ui_threads.h"
#include "../log.h"

#import <CFNetwork/CFNetwork.h>
#import <Foundation/Foundation.h>

#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <poll.h>
#include <pthread.h>
#include <sys/socket.h>
#include <unistd.h>

enum { SILENT_AFTER_MS = 5000, MOMENT_MS = 1500, MOST_REMEMBERED = 64, MOST_ADDRESSES = 8 };
enum { ASKING, ANSWERS, SILENT, UNKNOWN };

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t decided = PTHREAD_COND_INITIALIZER;
static NSMutableDictionary *states; /* "server:port" to one of the above */
static NSSet *remembered;

static NSString *list_path(void)
{
    const char *home = getenv("HOME");
    return home ? [NSString stringWithFormat:@"%s/Library/Caches/32Silicon/silent-servers.plist", home] : nil;
}

static void remember(NSString *server, BOOL silent)
{
    NSString *path = list_path();
    NSMutableArray *list = [NSMutableArray arrayWithContentsOfFile:path] ?: [NSMutableArray array];
    if ([list containsObject:server] == silent) return;
    if (silent) [list addObject:server];
    else [list removeObject:server];
    while ([list count] > MOST_REMEMBERED) [list removeObjectAtIndex:0];
    [[NSFileManager defaultManager] createDirectoryAtPath:[path stringByDeletingLastPathComponent] withIntermediateDirectories:YES attributes:nil error:NULL];
    [list writeToFile:path atomically:YES];
}

static int ask(NSString *server)
{
    NSRange colon = [server rangeOfString:@":" options:NSBackwardsSearch];
    struct addrinfo hints = {.ai_socktype = SOCK_STREAM}, *found = NULL;
    struct pollfd tries[MOST_ADDRESSES];
    int n = 0, state = UNKNOWN;
    if (getaddrinfo([[server substringToIndex:colon.location] UTF8String], [[server substringFromIndex:colon.location + 1] UTF8String], &hints, &found)) return UNKNOWN;
    for (struct addrinfo *a = found; a && n < MOST_ADDRESSES && state != ANSWERS; a = a->ai_next) {
        int s = socket(a->ai_family, a->ai_socktype, a->ai_protocol);
        if (s < 0) continue;
        fcntl(s, F_SETFD, FD_CLOEXEC);
        fcntl(s, F_SETFL, O_NONBLOCK);
        if (!connect(s, a->ai_addr, a->ai_addrlen) || errno == ECONNREFUSED) state = ANSWERS;
        if (state == ANSWERS || errno != EINPROGRESS) close(s);
        else tries[n++] = (struct pollfd){s, POLLOUT, 0};
    }
    freeaddrinfo(found);
    const uint64_t end = clock_gettime_nsec_np(CLOCK_UPTIME_RAW) + SILENT_AFTER_MS * 1000000ull;
    int open = n;
    while (open && state != ANSWERS) {
        const uint64_t now = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
        if (now >= end) {
            state = SILENT;
            break;
        }
        if (poll(tries, (nfds_t)n, (int)((end - now) / 1000000) + 1) <= 0) continue;
        for (int k = 0; k < n; ++k) {
            if (tries[k].fd < 0 || !tries[k].revents) continue;
            int error = 0;
            socklen_t size = sizeof(error);
            getsockopt(tries[k].fd, SOL_SOCKET, SO_ERROR, &error, &size);
            if (!error || error == ECONNREFUSED || error == ECONNRESET) state = ANSWERS;
            close(tries[k].fd);
            tries[k].fd = -1;
            --open;
        }
    }
    for (int k = 0; k < n; ++k)
        if (tries[k].fd >= 0) close(tries[k].fd);
    return state;
}

static void start_asking(NSString *server)
{
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_UTILITY, 0), ^{
        int state = ask(server);
        pthread_mutex_lock(&lock);
        states[server] = @(state);
        pthread_cond_broadcast(&decided);
        if (state != UNKNOWN) remember(server, state == SILENT);
        pthread_mutex_unlock(&lock);
        if (state == SILENT) s32_note("the server %s does not answer; the program's requests to it time out early from now on", [server UTF8String]);
    });
}

/* Behind a proxy it is the proxy that answers. */
static BOOL goes_straight(NSURL *url)
{
    NSDictionary *settings = [(id)CFNetworkCopySystemProxySettings() autorelease];
    NSArray *proxies = settings ? [(id)CFNetworkCopyProxiesForURL((CFURLRef)url, (CFDictionaryRef)settings) autorelease] : nil;
    return ![proxies count] || [[proxies[0] objectForKey:(id)kCFProxyTypeKey] isEqual:(id)kCFProxyTypeNone];
}

static BOOL is_silent(NSURL *url)
{
    NSString *scheme = [[url scheme] lowercaseString], *host = [[url host] lowercaseString];
    const BOOL secure = [scheme isEqual:@"https"];
    if (![host length] || (!secure && ![scheme isEqual:@"http"])) return NO;
    if ((s32_network_disabled() && !s32_host_is_loopback([host UTF8String])) || !goes_straight(url)) return NO;
    NSString *server = [NSString stringWithFormat:@"%@:%d", host, [url port] ? [[url port] intValue] : secure ? 443 : 80];
    pthread_mutex_lock(&lock);
    if (!states) {
        states = [NSMutableDictionary new];
        remembered = [[NSSet alloc] initWithArray:[NSArray arrayWithContentsOfFile:list_path()] ?: @[]];
    }
    if (!states[server]) {
        states[server] = @(ASKING);
        start_asking(server);
    }
    const BOOL known = [remembered containsObject:server];
    if (known) {
        struct timespec end;
        clock_gettime(CLOCK_REALTIME, &end);
        end.tv_sec += MOMENT_MS / 1000;
        end.tv_nsec += MOMENT_MS % 1000 * 1000000;
        if (end.tv_nsec >= 1000000000) ++end.tv_sec, end.tv_nsec -= 1000000000;
        while ([states[server] intValue] == ASKING && !pthread_cond_timedwait(&decided, &lock, &end)) {}
    }
    const int state = [states[server] intValue];
    pthread_mutex_unlock(&lock);
    return state == SILENT || (known && state == ASKING);
}

@interface S32SilentServer : NSURLProtocol
@end

@implementation S32SilentServer
+ (BOOL)canInitWithRequest:(NSURLRequest *)request
{
    @autoreleasepool {
        return is_silent([request URL]);
    }
}
+ (NSURLRequest *)canonicalRequestForRequest:(NSURLRequest *)request { return request; }
- (void)startLoading
{
    NSURL *url = [[self request] URL];
    [[self client] URLProtocol:self
              didFailWithError:[NSError errorWithDomain:NSURLErrorDomain code:NSURLErrorTimedOut userInfo:@{NSURLErrorFailingURLErrorKey: url}]];
}
- (void)stopLoading {}
@end

void s32_silent_servers_install(void) { [NSURLProtocol registerClass:[S32SilentServer class]]; }
