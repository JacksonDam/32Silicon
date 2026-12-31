// A program with many LDT entries, as Wine takes one for each thread, puts back the %gs that macOS gave it.
#include <architecture/i386/table.h>
#include <errno.h>
#include <i386/user_ldt.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>

static char area[4096];

int main(void)
{
    pthread_key_t key;
    unsigned short gs = 0, fs;
    unsigned first = 0, again;
    int made = 0, same = 0, kept = 0, reached = 0;
    pthread_key_create(&key, NULL);
    pthread_setspecific(key, (void *)0x1234);
    __asm__ volatile("movw %%gs, %0" : "=r"(gs));
    __asm__ volatile("movl %%gs:0, %0" : "=r"(first));
    for (int n = 0; n < 40; ++n) {
        union ldt_entry entry;
        unsigned base = (unsigned)area;
        memset(&entry, 0, sizeof(entry));
        entry.data.limit00 = 0xfff;
        entry.data.base00 = base & 0xffff;
        entry.data.base16 = base >> 16 & 0xff;
        entry.data.base24 = base >> 24;
        entry.data.type = DESC_DATA_WRITE;
        entry.data.dpl = 3;
        entry.data.present = 1;
        entry.data.stksz = DESC_DATA_32B;
        int index = i386_set_ldt(LDT_AUTO_ALLOC, &entry, 1);
        made += index > 0;
        *(int *)area = n + 100;
        int value = 0;
        fs = (unsigned short)(index << 3 | 7);
        __asm__ volatile("movw %1, %%fs; movl %%fs:0, %0" : "=r"(value) : "r"(fs));
        reached += value == n + 100;
        __asm__ volatile("movw %0, %%gs" : : "r"(gs));
        __asm__ volatile("movl %%gs:0, %0" : "=r"(again));
        same += again == first;
        kept += pthread_getspecific(key) == (void *)0x1234;
    }
    errno = 5;
    printf("entries %d, reached through %%fs %d, same data behind %%gs %d, thread's value kept %d, errno %d\n", made, reached, same, kept, errno);
    FILE *f = fopen("/dev/null", "w");
    printf("a file opens %d\n", f != NULL);
    return 0;
}
