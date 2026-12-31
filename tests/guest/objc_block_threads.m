// framework: Foundation
// sdk: 10.6
#import <Foundation/Foundation.h>
#include <Block.h>
#include <pthread.h>
#include <stdio.h>

typedef int (^Adder)(int);
enum { THREADS = 4, TURNS = 2000 };
static Adder shared;
static volatile int ready, turn;
static int wrong[THREADS];

/* Threads that put the same block into arrays at the same moment find it there again. */
static void *work(void *argument)
{
    int n = (int)(long)argument;
    for (int k = 1; k <= TURNS; ++k) {
        while (turn < k) pthread_yield_np();
        NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
        NSArray *all = [NSArray arrayWithObjects:@"first", shared, nil];
        if ([all indexOfObject:shared] != 1 || ![all containsObject:shared]) ++wrong[n];
        if (((Adder)[all objectAtIndex:1])(k) != k + 7) ++wrong[n];
        [pool drain];
        __sync_fetch_and_add(&ready, 1);
    }
    return NULL;
}

int main(void)
{
    int seven = 7;
    pthread_t threads[THREADS];
    shared = Block_copy(^(int x) { return x + seven; });
    for (int n = 0; n < THREADS; ++n) pthread_create(&threads[n], NULL, work, (void *)(long)n);
    for (int k = 1; k <= TURNS; ++k) {
        ready = 0;
        __sync_synchronize();
        turn = k;
        while (ready < THREADS) pthread_yield_np();
    }
    int sum = 0;
    for (int n = 0; n < THREADS; ++n) {
        pthread_join(threads[n], NULL);
        sum += wrong[n];
    }
    printf("%d threads, %d times: %d wrong\n", THREADS, TURNS, sum);
    Block_release(shared);
    return 0;
}
