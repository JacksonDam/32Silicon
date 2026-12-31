// environment: X64_JIT_AFTER=1
// expected
// System calls that write into pages with code that has already run. Under Rosetta they fail; on an Intel processor they do not.
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/sysctl.h>
#include <sys/uio.h>
#include <unistd.h>

enum { SIZE = 0x9000 };
static uint8_t *page;

/* mov eax, value; ret at every 16 bytes */
static void code(uint8_t *at, size_t size, int value)
{
    memset(at, 0xcc, size);
    for (size_t k = 0; k + 6 <= size; k += 16) {
        at[k] = 0xb8;
        memcpy(at + k + 1, &value, 4);
        at[k + 5] = 0xc3;
    }
}

static int run(size_t at)
{
    int sum = 0;
    for (int k = 0; k < 40; ++k) sum += ((int (*)(void))(page + at))();
    return sum / 40;
}

static void show(const char *what, long result) { printf("%s %ld: %d %d %d\n", what, result, run(0), run(0x5000), run(0x8ff0)); }

int main(void)
{
    char name[] = "/tmp/x64_code_XXXXXX";
    int file = mkstemp(name);
    uint8_t *bytes = malloc(SIZE);
    for (int k = 1; k < 6; ++k) {
        code(bytes, SIZE, k * 11);
        write(file, bytes, SIZE);
    }
    page = mmap(NULL, SIZE, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_ANON | MAP_PRIVATE, -1, 0);
    code(page, SIZE, 1);
    show("memory", 0);
    lseek(file, 0, SEEK_SET);
    show("read", read(file, page, SIZE));
    show("pread", pread(file, page, SIZE, SIZE));
    struct iovec parts[] = {{page, 0x4800}, {page + 0x4800, SIZE - 0x4800}};
    lseek(file, 2 * SIZE, SEEK_SET);
    show("readv", readv(file, parts, 2));
    FILE *f = fopen(name, "rb");
    setvbuf(f, NULL, _IONBF, 0);
    fseek(f, 3 * SIZE, SEEK_SET);
    show("fread", (long)fread(page, 16, SIZE / 16, f));
    fclose(f);

    int pair[2];
    socketpair(AF_UNIX, SOCK_STREAM, 0, pair);
    code(bytes, 1600, 66);
    write(pair[0], bytes, 1600);
    show("recv", recv(pair[1], page, 1600, MSG_WAITALL));

    /* results of other calls beside the code */
    struct stat *s = (struct stat *)(page + 0x1008);
    run(0x1000 - 16);
    printf("%d %lld\n", fstat(file, s), (long long)s->st_size);
    run(0);
    size_t *size = (size_t *)(page + 0x2008);
    int *cpus = (int *)(page + 0x2018);
    *size = 4;
    run(0);
    printf("%d %zu %d\n", sysctlbyname("hw.logicalcpu", cpus, size, NULL, 0), *size, *cpus > 0);
    run(0);
    printf("%d\n", pipe((int *)(page + 0x2008)));
    show("after", 0);
    close(file);
    unlink(name);
    return 0;
}
