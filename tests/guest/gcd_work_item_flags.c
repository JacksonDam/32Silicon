// target: 10.13
// Work items keep what they were made with on every way into a queue: a barrier waits for the others and runs alone.
#include <Block.h>
#include <dispatch/dispatch.h>
#include <pthread/qos.h>
#include <stdio.h>
#include <unistd.h>

static volatile int running, items, crowded;

static void around(const char *what, void (^submit)(dispatch_queue_t queue, dispatch_block_t item))
{
    dispatch_queue_t queue = dispatch_queue_create("shared", DISPATCH_QUEUE_CONCURRENT);
    dispatch_group_t group = dispatch_group_create();
    void (^work)(void) = ^{
        __sync_add_and_fetch(&running, 1);
        usleep(60000);
        __sync_sub_and_fetch(&running, 1);
    };
    items = crowded = 0;
    for (int round = 0; round < 2; ++round) {
        dispatch_block_t item = dispatch_block_create(DISPATCH_BLOCK_BARRIER, ^{
            if (running) crowded = 1;
            usleep(30000);
            if (running) crowded = 1;
            ++items;
        });
        for (int k = 0; k < 3; ++k) dispatch_group_async(group, queue, work);
        submit(queue, item);
        for (int k = 0; k < 3; ++k) dispatch_group_async(group, queue, work);
        dispatch_block_wait(item, DISPATCH_TIME_FOREVER);
        dispatch_group_wait(group, DISPATCH_TIME_FOREVER);
        Block_release(item);
    }
    printf("%s: ran %d, alone %d\n", what, items, !crowded);
    dispatch_release(group);
    dispatch_release(queue);
}

int main(void)
{
    around("dispatch_async", ^(dispatch_queue_t queue, dispatch_block_t item) { dispatch_async(queue, item); });
    around("dispatch_sync", ^(dispatch_queue_t queue, dispatch_block_t item) { dispatch_sync(queue, item); });
    around("dispatch_after", ^(dispatch_queue_t queue, dispatch_block_t item) {
        dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 1000000), queue, item);
        usleep(20000);
    });
    dispatch_group_t others = dispatch_group_create();
    around("dispatch_group_async", ^(dispatch_queue_t queue, dispatch_block_t item) { dispatch_group_async(others, queue, item); });
    around("dispatch_group_notify", ^(dispatch_queue_t queue, dispatch_block_t item) { dispatch_group_notify(others, queue, item); });
    around("dispatch_barrier_async", ^(dispatch_queue_t queue, dispatch_block_t item) { dispatch_barrier_async(queue, item); });
    dispatch_release(others);

    dispatch_queue_t queue = dispatch_queue_create("classes", DISPATCH_QUEUE_SERIAL);
    __block qos_class_t class = QOS_CLASS_UNSPECIFIED;
    dispatch_block_t quiet = dispatch_block_create_with_qos_class(DISPATCH_BLOCK_ENFORCE_QOS_CLASS, QOS_CLASS_UTILITY, 0, ^{ class = qos_class_self(); });
    dispatch_async(queue, quiet);
    dispatch_block_wait(quiet, DISPATCH_TIME_FOREVER);
    printf("class kept %d\n", class == QOS_CLASS_UTILITY);
    Block_release(quiet);

    quiet = dispatch_block_create(0, ^{ ++items; });
    items = 0;
    dispatch_suspend(queue);
    dispatch_async(queue, quiet);
    Block_release(quiet);
    dispatch_resume(queue);
    dispatch_sync(queue, ^{});
    printf("released before it ran: %d\n", items);
    dispatch_release(queue);
    return 0;
}
