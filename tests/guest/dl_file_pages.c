// A library whose file is replaced and removed while the program uses it, and changes to its pages, which stay in the program.
#include <dlfcn.h>
#include <fcntl.h>
#include <mach/mach.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

typedef int (*function)(int);

static uint8_t *bytes;
static size_t size;
static char folder[1024], path[1100], other[1100], linked[1100];

static void put(const char *to, const uint8_t *from)
{
    int fd = open(to, O_CREAT | O_TRUNC | O_WRONLY, 0755);
    if (write(fd, from, size) != (ssize_t)size) printf("could not write\n");
    close(fd);
}

static int same(const char *file, const uint8_t *as)
{
    uint8_t *now = malloc(size);
    int fd = open(file, O_RDONLY), ok = read(fd, now, size) == (ssize_t)size && !memcmp(now, as, size);
    close(fd);
    free(now);
    return ok;
}

static int right(void *library, int from, int to)
{
    const function *all = dlsym(library, "big_functions");
    int n = 0;
    for (int k = from; k < to; ++k) n += all[k](k * 7) == k * 21 + k;
    return n;
}

static long sum(void *library)
{
    const int *table = dlsym(library, "big_table");
    long s = 0;
    for (int k = 0; k < 32768; ++k) s += table[k] == k;
    return s;
}

/* a constant of the library, found in the file's bytes */
static uint8_t *constant(uint8_t *in, int value)
{
    for (size_t k = 0; k + 12 <= size; k += 4) {
        const int *at = (const int *)(void *)(in + k);
        if (at[0] == value && at[1] == value + 1 && at[2] == value + 2) return in + k;
    }
    return NULL;
}

/* A universal file whose part for this processor starts in the middle of a page: refused, or at the start of a page in memory. */
static int odd_place(uint32_t offset)
{
    uint32_t header[7] = {0xcafebabe, 1, 7, 3, offset, (uint32_t)size, 3};
    for (int k = 0; k < 7; ++k) header[k] = __builtin_bswap32(header[k]);
    int fd = open(other, O_CREAT | O_TRUNC | O_WRONLY, 0755), good;
    if (pwrite(fd, header, sizeof(header), 0) != (ssize_t)sizeof(header) || pwrite(fd, bytes, size, offset) != (ssize_t)size) printf("could not write\n");
    close(fd);
    void *library = dlopen(other, RTLD_NOW);
    Dl_info info;
    good = !library || (dladdr(dlsym(library, "big_table"), &info) && !((uintptr_t)info.dli_fbase & 4095) && right(library, 0, 16) == 16 && sum(library) == 32768);
    if (library) dlclose(library);
    unlink(other);
    return good;
}

int main(void)
{
    char from[1100];
    if (!getcwd(from, sizeof(from) - 40)) return 1;
    strcat(from, "/plug_pages/big.dylib");
    const char *temporary = getenv("TMPDIR");
    snprintf(folder, sizeof(folder), "%s/dl_file_pages.XXXXXX", temporary ? temporary : "/tmp");
    if (!mkdtemp(folder)) return 1;
    snprintf(path, sizeof(path), "%s/big.dylib", folder);
    snprintf(other, sizeof(other), "%s/new.dylib", folder);
    snprintf(linked, sizeof(linked), "%s/link", folder);

    struct stat st;
    int fd = open(from, O_RDONLY);
    fstat(fd, &st);
    size = (size_t)st.st_size;
    bytes = malloc(size);
    if (read(fd, bytes, size) != (ssize_t)size) return 1;
    close(fd);
    put(path, bytes);
    link(path, linked);

    void *library = dlopen(path, RTLD_NOW);
    if (!library) return printf("%s\n", dlerror()), 1;
    printf("opened %d", right(library, 0, 4));

    uint8_t *newer = malloc(size);
    memcpy(newer, bytes, size);
    *(int *)(void *)constant(newer, 20000) = -5;
    put(other, newer);
    rename(other, path);
    printf(", replaced %d %ld", right(library, 4, 8), sum(library));

    int *table = dlsym(library, "big_table");
    uint8_t *code = (uint8_t *)((const function *)dlsym(library, "big_functions"))[9];
    uintptr_t page = (uintptr_t)&table[10000] & ~4095u;
    if (vm_protect(mach_task_self(), page, 4096, 0, VM_PROT_READ | VM_PROT_WRITE | VM_PROT_COPY)) printf(" no table");
    table[10000] = 77;
    if (vm_protect(mach_task_self(), (uintptr_t)code & ~4095u, 4096, 0, VM_PROT_ALL | VM_PROT_COPY)) printf(" no code");
    code[0] = 0xb8, code[1] = 99, code[2] = code[3] = code[4] = 0, code[5] = 0xc3;
    vm_protect(mach_task_self(), (uintptr_t)code & ~4095u, 4096, 0, VM_PROT_READ | VM_PROT_EXECUTE);
    printf(", changed %d %d, the files %d %d\n", table[10000], ((function)code)(1), same(linked, bytes), same(path, newer));

    pid_t child = fork();
    if (!child) {
        table[10001] = 78;
        _exit(table[10000] == 77 && right(library, 0, 8) == 8 ? 5 : 6);
    }
    int status = 0;
    waitpid(child, &status, 0);
    printf("child %d, here %d, the file %d\n", WEXITSTATUS(status), table[10001], same(linked, bytes));

    unlink(path);
    unlink(linked);
    printf("removed %d %ld", right(library, 10, 16), sum(library));
    printf(", close %d\n", dlclose(library));
    put(path, newer);
    library = dlopen(path, RTLD_NOW);
    if (!library) return printf("%s\n", dlerror()), 1;
    table = dlsym(library, "big_table");
    printf("the new one: %d %d %d %d\n", right(library, 0, 16), table[20000], table[10000], table[10001]);
    dlclose(library);
    unlink(path);
    printf("odd places %d %d %d\n", odd_place(0x1008), odd_place(0x200), odd_place(0x3000));
    rmdir(folder);
    return 0;
}
