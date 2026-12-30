// sdk: 10.6
// link: $SDK/usr/lib/libcurl.4.dylib
/* The parts of libcurl that came with Mac OS X 10.7 to 10.10, against a web server that the program runs itself. */
#include <curl/curl.h>
#include <dlfcn.h>
#include <netinet/in.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

enum {
    CLOSESOCKETFUNCTION = CURLOPTTYPE_FUNCTIONPOINT + 208,
    CLOSESOCKETDATA = CURLOPTTYPE_OBJECTPOINT + 209,
    XFERINFOFUNCTION = CURLOPTTYPE_FUNCTIONPOINT + 219,
};
struct waitfd {
    curl_socket_t fd;
    short events, revents;
};
enum { WAIT_POLLIN = 1 };

static int listener, port;

static void *serve(void *context)
{
    for (int s; (s = accept(listener, NULL, NULL)) >= 0;) {
        char request[4096];
        for (ssize_t got; (got = read(s, request, sizeof(request))) > 0;) {
            usleep(20000);
            static const char reply[] = "HTTP/1.1 200 OK\r\nContent-Length: 11\r\n\r\nhello again";
            write(s, reply, sizeof(reply) - 1);
        }
        close(s);
    }
    return NULL;
}

static size_t collect(void *bytes, size_t size, size_t count, void *context)
{
    *(size_t *)context += size * count;
    return size * count;
}

struct closed {
    int count;
    curl_socket_t last;
};

static int closing(void *context, curl_socket_t s)
{
    struct closed *closed = context;
    ++closed->count;
    closed->last = s;
    return close(s);
}

static int transferred(void *context, curl_off_t total, curl_off_t now, curl_off_t up_total, curl_off_t up)
{
    curl_off_t *last = context;
    if (total == 11 && now > last[0]) last[0] = now;
    last[1] += up_total + up;
    return 0;
}

static int counted(void *context, double total, double now, double up_total, double up)
{
    ++*(int *)context;
    return 0;
}

static CURL *request(size_t *size)
{
    char url[64];
    snprintf(url, sizeof(url), "http://127.0.0.1:%d/", port);
    CURL *curl = curl_easy_init();
    curl_easy_setopt(curl, CURLOPT_URL, url);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, collect);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, size);
    return curl;
}

int main(void)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    signal(SIGPIPE, SIG_IGN);
    curl_global_init(CURL_GLOBAL_ALL);
    struct sockaddr_in at;
    socklen_t length = sizeof(at);
    memset(&at, 0, sizeof(at));
    at.sin_family = AF_INET;
    at.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    listener = socket(AF_INET, SOCK_STREAM, 0);
    if (bind(listener, (struct sockaddr *)&at, sizeof(at)) || listen(listener, 8) || getsockname(listener, (struct sockaddr *)&at, &length)) return 1;
    port = ntohs(at.sin_port);
    pthread_t thread;
    pthread_create(&thread, NULL, serve, NULL);

    size_t size = 0;
    curl_off_t last[2] = {0, 0};
    struct closed closed = {0, -1}, other = {0, -1};
    CURL *curl = request(&size);
    int set = (int)curl_easy_setopt(curl, XFERINFOFUNCTION, transferred);
    curl_easy_setopt(curl, CURLOPT_PROGRESSDATA, last);
    curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
    printf("set %d %d %d\n", set, (int)curl_easy_setopt(curl, CLOSESOCKETFUNCTION, closing), (int)curl_easy_setopt(curl, CLOSESOCKETDATA, &closed));
    int done = (int)curl_easy_perform(curl);
    printf("easy: %d, %d bytes, progress %d sent %d, closed %d\n", done, (int)size, (int)last[0], (int)last[1], closed.count);
    curl_easy_cleanup(curl);
    printf("after cleanup: closed %d, open %d\n", closed.count, closed.last >= 0 && write(closed.last, "", 0) == 0);

    /* libcurl writes its table of progress to stderr when a handle has no progress function */
    int calls[2] = {0, 0}, errors = dup(2);
    FILE *table = tmpfile();
    size = 0;
    curl = request(&size);
    curl_easy_setopt(curl, CURLOPT_PROGRESSFUNCTION, counted);
    curl_easy_setopt(curl, CURLOPT_PROGRESSDATA, &calls[0]);
    curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
    CURL *copy = curl_easy_duphandle(curl);
    curl_easy_setopt(copy, CURLOPT_PROGRESSDATA, &calls[1]);
    dup2(fileno(table), 2);
    done = (int)curl_easy_perform(copy);
    dup2(errors, 2);
    printf("a copy: %d, %d bytes, its progress %d, the first one's %d, table %d\n", done, (int)size, calls[1] > 0, calls[0],
           (int)lseek(fileno(table), 0, SEEK_END));
    curl_easy_cleanup(copy);
    curl_easy_cleanup(curl);

    CURLMcode (*wait_for)(CURLM *, struct waitfd *, unsigned, int, int *) = dlsym(RTLD_DEFAULT, "curl_multi_wait");
    if (!wait_for) return 2;
    CURLM *multi = curl_multi_init();
    int ready = -1, running = 1, waits = 0, timely = 0;
    printf("nothing to wait for: %d", (int)wait_for(multi, NULL, 0, 0, &ready));
    printf(" ready %d\n", ready);
    int ends[2];
    pipe(ends);
    write(ends[1], "x", 1);
    struct waitfd extra = {ends[0], WAIT_POLLIN, 0};
    printf("a pipe: %d", (int)wait_for(multi, &extra, 1, 5000, &ready));
    printf(" ready %d events %d\n", ready, extra.revents);
    size = 0;
    curl = request(&size);
    curl_easy_setopt(curl, CLOSESOCKETDATA, &other);
    curl_easy_setopt(curl, CLOSESOCKETFUNCTION, closing);
    curl_multi_add_handle(multi, curl);
    while (running && waits < 1000) {
        while (curl_multi_perform(multi, &running) == CURLM_CALL_MULTI_PERFORM) {}
        if (!running) break;
        if (wait_for(multi, NULL, 0, 5000, &ready)) return 3;
        ++waits;
        timely += ready > 0;
    }
    printf("multi: %d bytes, few waits %d, woken by data %d\n", (int)size, waits < 50, timely > 0);
    curl_multi_remove_handle(multi, curl);
    curl_easy_cleanup(curl);
    printf("kept open: %d\n", other.count == 0);
    curl_multi_cleanup(multi);
    printf("closed with the multi handle: %d, others %d\n", other.count, closed.count);
    printf("no handle: %d\n", (int)wait_for(NULL, NULL, 0, 0, &ready));
    multi = curl_multi_init();
    curl = curl_easy_init();
    curl_easy_setopt(curl, CURLOPT_URL, "http://32silicon.invalid/");
    printf("no connection: add %d", (int)curl_multi_add_handle(multi, curl));
    for (running = 1, waits = 0; running && waits < 100; ++waits) {
        while (curl_multi_perform(multi, &running) == CURLM_CALL_MULTI_PERFORM) {}
        if (running) wait_for(multi, NULL, 0, 100, &ready);
    }
    int left = 0;
    CURLMsg *end = curl_multi_info_read(multi, &left);
    int failed = end && (end->data.result == CURLE_COULDNT_CONNECT || end->data.result == CURLE_COULDNT_RESOLVE_HOST);
    printf(" done %d failed %d\n", end && end->msg == CURLMSG_DONE, failed);
    curl_multi_remove_handle(multi, curl);
    curl_easy_cleanup(curl);
    curl_multi_cleanup(multi);
    curl_global_cleanup();
    return 0;
}
