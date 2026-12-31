#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <ftw.h>
#include <fts.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <spawn.h>
#include <unistd.h>

static int seen;
static int walk(const char *path, const struct stat *st, int kind, struct FTW *where)
{
    ++seen;
    return 0;
}
static int by_name(const FTSENT **a, const FTSENT **b) { return strcmp((*a)->fts_name, (*b)->fts_name); }
static int only(const struct dirent *e) { return e->d_name[0] == 'f'; }

static int cookie_write(void *cookie, const char *text, int n)
{
    *(int *)cookie += n;
    return n;
}

int main(void)
{
    char folder[] = "/tmp/x64filesXXXXXX", path[200], text[100] = "";
    if (!mkdtemp(folder)) return 1;
    snprintf(path, sizeof(path), "%s/f1", folder);
    FILE *f = fopen(path, "w+");
    fprintf(f, "line one\nline %d\n", 2);
    rewind(f);
    while (fgets(text, sizeof(text), f)) printf("%s", text);
    fseek(f, 5, SEEK_SET);
    printf("%ld %c\n", ftell(f), fgetc(f));
    fclose(f);
    struct stat st;
    printf("%d %lld %o\n", stat(path, &st), st.st_size, st.st_mode & S_IFMT);
    int fd = open(path, O_RDWR | O_CREAT, 0600);
    printf("%lld\n", lseek(fd, 0, SEEK_END));
    write(fd, "more", 4);
    printf("%zd [%.4s]\n", pread(fd, text, 4, 16), text);
    printf("%d %d\n", fcntl(fd, F_GETFD), fcntl(fd, F_SETFD, FD_CLOEXEC));
    printf("%d\n", fcntl(fd, F_GETFD));
    ftruncate(fd, 5000);
    char *map = mmap(NULL, 5000, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    printf("%.4s %d\n", map, map[4999]);
    memcpy(map, "LINE", 4);
    munmap(map, 5000);
    char *part = mmap(NULL, 904, PROT_READ, MAP_PRIVATE, fd, 4096);
    printf("%d %d\n", part != MAP_FAILED, part[0]);
    munmap(part, 904);
    pread(fd, text, 4, 0);
    printf("%.4s\n", text);
    close(fd);
    for (int k = 2; k < 5; ++k) {
        snprintf(path, sizeof(path), "%s/%c%d", folder, k == 4 ? 'g' : 'f', k);
        close(open(path, O_CREAT | O_WRONLY, 0644));
    }
    struct dirent **list;
    int n = scandir(folder, &list, only, alphasort);
    for (int k = 0; k < n; ++k) printf("%s %d\n", list[k]->d_name, list[k]->d_type);
    DIR *d = opendir(folder);
    int entries = 0;
    while (readdir(d)) ++entries;
    closedir(d);
    printf("%d\n", entries);
    nftw(folder, walk, 10, FTW_PHYS);
    printf("%d\n", seen);
    char *paths[] = {folder, NULL};
    FTS *tree = fts_open(paths, FTS_PHYSICAL, by_name);
    for (FTSENT *e; (e = fts_read(tree));)
        if (e->fts_info == FTS_F) printf("%s ", e->fts_name);
    fts_close(tree);
    puts("");
    errno = 0;
    printf("%d %d %s\n", open("/no/such/file", O_RDONLY), errno, strerror(errno));
    int written = 0;
    FILE *own = funopen(&written, NULL, cookie_write, NULL, NULL);
    fprintf(own, "12345%d", 678);
    fclose(own);
    printf("%d\n", written);
    int ends[2];
    pipe(ends);
    fflush(stdout);
    pid_t child = fork();
    if (!child) {
        write(ends[1], "child", 5);
        _exit(9);
    }
    int status;
    waitpid(child, &status, 0);
    memset(text, 0, sizeof(text));
    read(ends[0], text, 5);
    printf("%s %d\n", text, WEXITSTATUS(status));
    FILE *p = popen("echo from a shell", "r");
    fgets(text, sizeof(text), p);
    printf("%s%d\n", text, pclose(p));
    status = system("exit 4");
    printf("%d\n", WEXITSTATUS(status));
    snprintf(path, sizeof(path), "rm -r %s", folder);
    printf("%d\n", system(path));
    printf("%ld %d\n", sysconf(_SC_PAGESIZE), access(folder, F_OK));
    return 0;
}
