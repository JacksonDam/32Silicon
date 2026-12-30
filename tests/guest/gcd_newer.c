// target: 10.14
// Grand Central Dispatch after 10.6: data objects, reading and writing in the background, work items and queue attributes.
#include <Block.h>
#include <dispatch/dispatch.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

static void wait_for(dispatch_semaphore_t s)
{
    if (dispatch_semaphore_wait(s, dispatch_time(DISPATCH_TIME_NOW, 10 * NSEC_PER_SEC))) printf("  timed out\n");
}

static void print(const char *label, dispatch_data_t data)
{
    const void *bytes = NULL;
    size_t size = 0;
    dispatch_data_t map = dispatch_data_create_map(data, &bytes, &size);
    printf("%s: %d bytes \"%.*s\"\n", label, (int)size, (int)size, (const char *)bytes);
    dispatch_release(map);
}

static void data_objects(void)
{
    __block int freed = 0;
    dispatch_semaphore_t done = dispatch_semaphore_create(0);
    char *text = strdup("hello, "), here[] = "world";
    dispatch_data_t a = dispatch_data_create(text, 7, dispatch_get_global_queue(0, 0), ^{
      freed = 1;
      free(text);
      dispatch_semaphore_signal(done);
    });
    dispatch_data_t b = dispatch_data_create(here, 5, NULL, DISPATCH_DATA_DESTRUCTOR_DEFAULT);
    memset(here, 'x', 5);
    dispatch_data_t both = dispatch_data_create_concat(a, b), part = dispatch_data_create_subrange(both, 3, 6);
    print("both", both);
    print("part", part);
    printf("sizes %d %d %d\n", (int)dispatch_data_get_size(both), (int)dispatch_data_get_size(part),
           (int)dispatch_data_get_size(dispatch_data_empty));
    dispatch_data_apply(both, ^bool(dispatch_data_t region, size_t offset, const void *bytes, size_t size) {
      printf("  region at %d: \"%.*s\", object %d\n", (int)offset, (int)size, (const char *)bytes,
             (int)dispatch_data_get_size(region) == (int)size);
      return true;
    });
    __block int regions = 0;
    bool r = dispatch_data_apply(both, ^bool(dispatch_data_t region, size_t offset, const void *bytes, size_t size) {
      ++regions;
      return false;
    });
    printf("stopped after %d: %d\n", regions, r);
    size_t offset = 99;
    dispatch_data_t region = dispatch_data_copy_region(both, 9, &offset);
    print("region of byte 9", region);
    printf("at %d\n", (int)offset);
    void *page = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0);
    strcpy(page, "mapped");
    dispatch_data_t mapped = dispatch_data_create(page, 6, NULL, DISPATCH_DATA_DESTRUCTOR_MUNMAP),
                    taken = dispatch_data_create(strdup("taken"), 5, NULL, DISPATCH_DATA_DESTRUCTOR_FREE);
    print("mapped", mapped);
    print("taken", taken);
    dispatch_release(mapped);
    dispatch_release(taken);
    dispatch_release(region);
    dispatch_release(part);
    dispatch_release(a);
    dispatch_release(b);
    printf("freed early %d\n", freed);
    dispatch_release(both);
    wait_for(done);
    printf("freed %d\n", freed);
    dispatch_release(done);
}

static void channels(void)
{
    char path[] = "/tmp/gcd_newer.XXXXXX";
    int fd = mkstemp(path);
    dispatch_queue_t queue = dispatch_queue_create("io", NULL);
    dispatch_semaphore_t done = dispatch_semaphore_create(0);
    dispatch_data_t text = dispatch_data_create("0123456789abcdef", 16, NULL, NULL);
    dispatch_write(fd, text, queue, ^(dispatch_data_t rest, int error) {
      printf("written, left %d, error %d\n", rest ? (int)dispatch_data_get_size(rest) : 0, error);
      dispatch_semaphore_signal(done);
    });
    wait_for(done);
    lseek(fd, 4, SEEK_SET);
    dispatch_read(fd, 6, queue, ^(dispatch_data_t data, int error) {
      print("read", data);
      printf("error %d\n", error);
      dispatch_semaphore_signal(done);
    });
    wait_for(done);
    lseek(fd, 0, SEEK_SET);
    dispatch_io_t channel = dispatch_io_create(DISPATCH_IO_RANDOM, fd, queue, ^(int error) {
      printf("closed %d\n", error);
      dispatch_semaphore_signal(done);
    });
    printf("same descriptor %d\n", dispatch_io_get_descriptor(channel) == fd);
    dispatch_io_set_low_water(channel, SIZE_MAX);
    __block size_t total = 0;
    dispatch_io_read(channel, 10, SIZE_MAX, queue, ^(bool finished, dispatch_data_t data, int error) {
      if (data && dispatch_data_get_size(data)) print("from the channel", data);
      total += data ? dispatch_data_get_size(data) : 0;
      if (finished) {
          printf("finished, %d in all, error %d\n", (int)total, error);
          dispatch_semaphore_signal(done);
      }
    });
    wait_for(done);
    dispatch_io_write(channel, 2, text, queue, ^(bool finished, dispatch_data_t data, int error) {
      if (!finished) return;
      printf("channel wrote, error %d\n", error);
      dispatch_semaphore_signal(done);
    });
    wait_for(done);
    dispatch_io_barrier(channel, ^{
      char back[32] = "";
      printf("behind the barrier: %d", (int)pread(fd, back, 31, 0));
      printf(" \"%s\"\n", back);
      dispatch_semaphore_signal(done);
    });
    wait_for(done);
    dispatch_io_close(channel, 0);
    dispatch_release(channel);
    wait_for(done);
    close(fd);
    dispatch_io_t missing = dispatch_io_create_with_path(DISPATCH_IO_STREAM, "/tmp/gcd_newer_not_there", O_RDONLY, 0, queue, ^(int error) {
      printf("missing file: %s\n", error == ENOENT ? "ENOENT" : strerror(error));
      dispatch_semaphore_signal(done);
    });
    if (missing) {
        dispatch_io_read(missing, 0, 1, queue, ^(bool finished, dispatch_data_t data, int error) {
          if (finished) dispatch_semaphore_signal(done);
        });
        wait_for(done);
        dispatch_io_close(missing, 0);
        dispatch_release(missing);
        wait_for(done);
    }
    unlink(path);
    dispatch_release(text);
    dispatch_release(done);
    dispatch_release(queue);
}

static void work_items(void)
{
    dispatch_queue_t queue = dispatch_queue_create("items", DISPATCH_QUEUE_SERIAL);
    __block int ran = 0, after = 0;
    dispatch_block_t first = dispatch_block_create(0, ^{ ran += 1; }), second = dispatch_block_create(DISPATCH_BLOCK_BARRIER, ^{ ran += 10; });
    dispatch_suspend(queue);
    dispatch_async(queue, first);
    dispatch_async(queue, second);
    dispatch_block_notify(first, queue, ^{ after = ran; });
    dispatch_block_cancel(second);
    printf("cancelled %d %d\n", dispatch_block_testcancel(first) != 0, dispatch_block_testcancel(second) != 0);
    printf("waiting %d\n", dispatch_block_wait(first, dispatch_time(DISPATCH_TIME_NOW, 1000000)) != 0);
    dispatch_resume(queue);
    printf("done %d\n", (int)dispatch_block_wait(first, DISPATCH_TIME_FOREVER));
    dispatch_sync(queue, ^{});
    printf("ran %d, after it %d\n", ran, after);
    Block_release(first);
    first = dispatch_block_create(0, ^{ ran += 2; });
    first();
    printf("called: %d\n", ran);
    dispatch_block_t kept = Block_copy(first);
    Block_release(first);
    kept();
    printf("a kept copy: %d\n", ran);
    Block_release(kept);
    Block_release(second);
    dispatch_block_perform(0, ^{ ran += 100; });
    printf("performed: %d\n", ran);
    dispatch_group_t group = dispatch_group_create();
    dispatch_block_t third = dispatch_block_create_with_qos_class(0, QOS_CLASS_UTILITY, -3, ^{ ran += 1000; });
    dispatch_group_async(group, queue, third);
    dispatch_group_wait(group, DISPATCH_TIME_FOREVER);
    printf("in a group: %d\n", ran);
    Block_release(third);
    dispatch_release(group);
    dispatch_release(queue);
}

static void count(void *context) { ++*(int *)context; }

static void queues(void)
{
    int priority = 1;
    dispatch_queue_attr_t attributes = dispatch_queue_attr_make_with_qos_class(DISPATCH_QUEUE_CONCURRENT, QOS_CLASS_UTILITY, -4);
    dispatch_queue_t quiet = dispatch_queue_create("quiet", attributes);
    printf("class %d", dispatch_queue_get_qos_class(quiet, &priority) == QOS_CLASS_UTILITY);
    printf(" priority %d\n", priority);
    dispatch_queue_t sleeping = dispatch_queue_create("sleeping", dispatch_queue_attr_make_initially_inactive(DISPATCH_QUEUE_SERIAL));
    dispatch_queue_t child = dispatch_queue_create_with_target("child", DISPATCH_QUEUE_SERIAL, quiet);
    __block int woke = 0;
    dispatch_async(sleeping, ^{ woke = 1; });
    usleep(20000);
    printf("asleep %d\n", !woke);
    dispatch_activate(sleeping);
    dispatch_sync(sleeping, ^{});
    printf("awake %d, child is \"%s\"\n", woke, dispatch_queue_get_label(child));
    int calls = 0;
    dispatch_async_and_wait_f(child, &calls, count);
    dispatch_barrier_async_and_wait_f(quiet, &calls, count);
    __block int here = 0;
    dispatch_async_and_wait(child, ^{
      dispatch_assert_queue(child);
      dispatch_assert_queue_not(sleeping);
      here = 1;
    });
    printf("waited for %d and %d\n", calls, here);
    dispatch_semaphore_t done = dispatch_semaphore_create(0);
    dispatch_source_t source = dispatch_source_create(DISPATCH_SOURCE_TYPE_DATA_ADD, 0, 0, child);
    __block int registered = 0;
    dispatch_source_set_registration_handler(source, ^{ registered = 1; });
    dispatch_source_set_event_handler(source, ^{
      printf("registered first %d, added %d\n", registered, (int)dispatch_source_get_data(source));
      dispatch_semaphore_signal(done);
    });
    dispatch_source_merge_data(source, 7);
    dispatch_resume(source);
    wait_for(done);
    dispatch_source_cancel(source);
    dispatch_release(source);
    dispatch_source_t pressure = dispatch_source_create(DISPATCH_SOURCE_TYPE_MEMORYPRESSURE, 0,
                                                        DISPATCH_MEMORYPRESSURE_WARN | DISPATCH_MEMORYPRESSURE_CRITICAL, child);
    printf("memory pressure source %d\n", pressure != NULL);
    if (pressure) {
        dispatch_resume(pressure);
        dispatch_source_cancel(pressure);
        dispatch_release(pressure);
    }
    dispatch_release(child);
    dispatch_release(quiet);
    dispatch_release(sleeping);
}

int main(void)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    data_objects();
    channels();
    work_items();
    queues();
    return 0;
}
