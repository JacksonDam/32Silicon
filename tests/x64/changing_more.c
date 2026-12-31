/* Code that changes in ways for which the system's translator is no model; the results are computed. */
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

typedef uint64_t function(void);

/* mov eax, value; ret */
static void constant(uint8_t *at, uint32_t value)
{
    *at++ = 0xb8;
    memcpy(at, &value, 4);
    at[4] = 0xc3;
}

/* Written at one address, executed at another. macOS on Apple silicon does not run this itself: SIGBUS. */
static void two_addresses(int executable_first)
{
    char name[32];
    snprintf(name, sizeof(name), "/two%d", getpid());
    int fd = shm_open(name, O_RDWR | O_CREAT | O_EXCL, 0600);
    shm_unlink(name);
    ftruncate(fd, 32768);
    uint8_t *code = NULL, *data;
    if (executable_first) code = mmap(NULL, 32768, PROT_READ | PROT_EXEC, MAP_SHARED, fd, 0);
    data = mmap(NULL, 32768, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (!executable_first) code = mmap(NULL, 32768, PROT_READ | PROT_EXEC, MAP_SHARED, fd, 0);
    if (fd < 0 || data == MAP_FAILED || code == MAP_FAILED) {
        printf("two addresses: %d %d %d\n", fd < 0, data == MAP_FAILED, code == MAP_FAILED);
        return;
    }
    uint64_t sum = 0;
    for (uint32_t k = 0; k < 200; ++k) {
        constant(data + 64, k / 20);
        sum = sum * 3 + ((function *)(code + 64))();
    }
    printf("two addresses %llx\n", sum);
    munmap(code, 32768);
    munmap(data, 32768);
    close(fd);
}

/* A loop decodes what follows it, as programs do that hide their code. Under macOS on Apple silicon this crashes now and then. */
static void hidden(void)
{
    static const uint8_t code[] = {0x31, 0xc0,                         /* xor %eax, %eax */
                                   0x80, 0x34, 0x37, 0x5a,             /* 1: xorb $0x5a, (%rdi,%rsi) */
                                   0x48, 0xff, 0xc6,                   /* inc %rsi */
                                   0x75, 0xf7,                         /* jne 1b */
                                   0x05, 1, 0, 0, 0,                   /* add $1, %eax */
                                   0x05, 2, 0, 0, 0,                   /* add $2, %eax */
                                   0xc3};
    uint8_t *page = mmap(NULL, 32768, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_ANON | MAP_PRIVATE, -1, 0);
    uint64_t sum = 0;
    for (int k = 0; k < 100; ++k) {
        memcpy(page + 300, code, sizeof(code));
        page[300 + 12 + k % 4] = (uint8_t)k;
        page[300 + 17 + k % 3] = (uint8_t)(k * 3);
        for (unsigned n = 11; n < sizeof(code); ++n) page[300 + n] ^= 0x5a;
        sum = sum * 3 + ((uint64_t (*)(uint64_t, uint64_t))(page + 300))((uint64_t)(page + 300 + sizeof(code)), -(uint64_t)(sizeof(code) - 11));
    }
    printf("hidden %llx\n", sum);
}

int main(void)
{
    two_addresses(0);
    two_addresses(1);
    hidden();
    return 0;
}
