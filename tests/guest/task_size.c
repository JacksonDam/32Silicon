#include <mach/mach.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>

#define PIECE (64u << 20)

static unsigned long long size(void)
{
    struct task_basic_info_64 info;
    mach_msg_type_number_t count = TASK_BASIC_INFO_64_COUNT;
    memset(&info, 0xaa, sizeof(info));
    return task_info(mach_task_self(), TASK_BASIC_INFO_64, (task_info_t)&info, &count) ? 0 : info.virtual_size;
}

int main(void)
{
    unsigned words[16];
    memset(words, 0xaa, sizeof(words));
    mach_msg_type_number_t count = 16;
    int r = task_info(mach_task_self(), TASK_BASIC_INFO_64, (task_info_t)words, &count);
    struct task_basic_info_64 *info = (struct task_basic_info_64 *)words;
    printf("wide %d, %u words, suspended %d, fits %d, resident %d, policy %d\n", r, count, info->suspend_count,
           info->virtual_size > 0 && info->virtual_size <= 1ull << 32,
           info->resident_size > 0 && info->resident_size <= info->virtual_size, info->policy);
    printf("untouched %d\n", words[10] == 0xaaaaaaaa);

    unsigned long long before = size();
    void *piece = mmap(NULL, PIECE, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0);
    unsigned long long with = size();
    munmap(piece, PIECE);
    printf("a mapping adds %d, unmapping takes %d\n", with - before == PIECE, with - size() == PIECE);

    struct task_basic_info_32 narrow;
    count = TASK_BASIC_INFO_32_COUNT;
    r = task_info(mach_task_self(), TASK_BASIC_INFO_32, (task_info_t)&narrow, &count);
    printf("narrow %d, %u words, same size %d\n", r, count, narrow.virtual_size == (unsigned)size());
    count = TASK_BASIC_INFO_32_COUNT;
    r = task_info(mach_task_self(), TASK_BASIC2_INFO_32, (task_info_t)&narrow, &count);
    printf("most %d, %u words, same size %d\n", r, count, narrow.virtual_size == (unsigned)size());
    count = TASK_BASIC_INFO_64_COUNT - 1;
    printf("too small %d\n", task_info(mach_task_self(), TASK_BASIC_INFO_64, (task_info_t)words, &count));
    return 0;
}
