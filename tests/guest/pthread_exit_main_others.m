// framework: Foundation
/* When the main thread leaves with pthread_exit, the threads that macOS made for the program go on too. */
#import <Foundation/Foundation.h>
#include <dispatch/dispatch.h>
#include <pthread.h>
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>

@interface Worker : NSObject
@end

static void work(void *name)
{
    usleep(250000);
    printf("%s ran on\n", (const char *)name);
}

@implementation Worker
- (void)run:(id)name { work((void *)[name UTF8String]); }
@end

static void more(void *name)
{
    usleep(150000);
    dispatch_async_f(dispatch_get_global_queue(0, 0), name, work);
}

static void leave(int way)
{
    if (way == 0) [NSThread detachNewThreadSelector:@selector(run:) toTarget:[Worker new] withObject:@"a thread"];
    if (way == 1) dispatch_async_f(dispatch_get_global_queue(0, 0), "a queue", work);
    if (way == 2) dispatch_async_f(dispatch_get_global_queue(0, 0), "a queue's next work", more);
    usleep(50000);
    pthread_exit(NULL);
}

int main(int argc, char **argv)
{
    setvbuf(stdout, NULL, _IOLBF, 0);
    if (argc > 1) leave(atoi(argv[1]));
    for (int way = 0; way < 3; ++way) {
        char line[100] = "nothing\n", number[] = {'0' + way, 0};
        int ends[2];
        pipe(ends);
        pid_t child = fork();
        if (!child) {
            dup2(ends[1], 1);
            close(ends[0]);
            close(ends[1]);
            execl(argv[0], argv[0], number, NULL);
            _exit(9);
        }
        close(ends[1]);
        FILE *f = fdopen(ends[0], "r");
        fgets(line, sizeof(line), f);
        printf("%s", line);
        fclose(f);
        kill(child, SIGKILL); /* a process whose program uses queues may stay without threads for good */
        waitpid(child, NULL, 0);
    }
    return 0;
}
