/* A server that answers nothing makes a program wait for the whole timeout once, not at every start. Nothing has the address
   127.0.0.2 on a Mac, so packets to it are dropped. */
#import <Foundation/Foundation.h>
#include <arpa/inet.h>
#include <mach-o/dyld.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

static NSString *list_path(void) { return [NSHomeDirectory() stringByAppendingPathComponent:@"Library/Caches/32Silicon/silent-servers.plist"]; }

static void load(const char *title, NSString *address, double timeout)
{
    NSError *error = nil;
    NSDate *start = [NSDate date];
    NSURLRequest *request = [NSURLRequest requestWithURL:[NSURL URLWithString:address] cachePolicy:NSURLRequestReloadIgnoringLocalCacheData
                                         timeoutInterval:timeout];
    NSData *data = [NSURLConnection sendSynchronousRequest:request returningResponse:NULL error:&error];
    double waited = -[start timeIntervalSinceNow];
    printf("%s: %s, error %d, %s\n", title, data ? [[[[NSString alloc] initWithData:data encoding:NSUTF8StringEncoding] autorelease] UTF8String] : "nothing",
           (int)[error code], waited < 3.5 ? "soon" : "late");
    fflush(stdout);
}

static void *serve(void *context)
{
    int listener = *(int *)context;
    for (;;) {
        char buffer[2048];
        int s = accept(listener, NULL, NULL);
        if (s < 0) return NULL;
        if (read(s, buffer, sizeof(buffer)) > 0) {
            const char *answer = "HTTP/1.1 200 OK\r\nContent-Type: text/plain\r\nContent-Length: 5\r\nConnection: close\r\n\r\nhello";
            write(s, answer, strlen(answer));
        }
        close(s);
    }
}

static void show_list(void)
{
    printf("remembered: %s\n", [[[NSArray arrayWithContentsOfFile:list_path()] componentsJoinedByString:@", "] UTF8String]);
}

static int again(int port)
{
    char self[1024], text[16];
    uint32_t size = sizeof(self);
    int status = -1;
    if (_NSGetExecutablePath(self, &size)) return -1;
    fflush(stdout);
    snprintf(text, sizeof(text), "%d", port);
    pid_t pid = fork();
    if (!pid) {
        execl(self, self, text, (char *)NULL);
        _exit(9);
    }
    waitpid(pid, &status, 0);
    return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

int main(int argc, char **argv)
{
    NSAutoreleasePool *pool = [NSAutoreleasePool new];
    signal(SIGPIPE, SIG_IGN);
    if (argc > 1) {
        load("the next start", @"http://127.0.0.2:8123/keys", 20);
        load("the next start, another port", @"http://127.0.0.2:8124/keys", 2);
        load("one that answers again", [NSString stringWithFormat:@"http://127.0.0.1:%s/", argv[1]], 20);
        return 0;
    }
    load("first", @"http://127.0.0.2:8123/keys", 5);
    for (int k = 0; k < 100 && ![[NSArray arrayWithContentsOfFile:list_path()] count]; ++k) usleep(50000);
    show_list();
    load("later", @"http://127.0.0.2:8123/keys", 20);

    int listener = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in a = {.sin_len = sizeof(a), .sin_family = AF_INET, .sin_addr = {htonl(INADDR_LOOPBACK)}};
    socklen_t size = sizeof(a);
    bind(listener, (struct sockaddr *)&a, size);
    listen(listener, 8);
    getsockname(listener, (struct sockaddr *)&a, &size);
    const int port = ntohs(a.sin_port);
    pthread_t thread;
    pthread_create(&thread, NULL, serve, &listener);
    load("one that answers", [NSString stringWithFormat:@"http://127.0.0.1:%d/", port], 20);
    show_list();
    [[[NSArray arrayWithContentsOfFile:list_path()] arrayByAddingObject:[NSString stringWithFormat:@"127.0.0.1:%d", port]] writeToFile:list_path() atomically:YES];
    printf("ended with %d\n", again(port));
    show_list();
    [pool drain];
    return 0;
}
