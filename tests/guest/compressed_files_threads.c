// Compressed files opened and closed on several threads at once: one thread's new file often lies where another's just was.
#include <bzlib.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <zlib.h>

enum { THREADS = 6, ROUNDS = 8000 };

static char gz_path[64] = "/tmp/compressed_gz.XXXXXX", bz_path[64] = "/tmp/compressed_bz.XXXXXX";
static int wrong;

static void *read_gz(void *unused)
{
    for (int k = 0; k < ROUNDS; ++k) {
        char text[4] = "";
        gzFile f = gzopen(gz_path, "rb");
        if (!f || gzread(f, text, 3) != 3 || memcmp(text, "abc", 3) || gzclose(f)) __sync_add_and_fetch(&wrong, 1);
    }
    return unused;
}

static void *read_bz(void *unused)
{
    for (int k = 0; k < ROUNDS / 40; ++k) {
        char text[4] = "";
        BZFILE *f = BZ2_bzopen(bz_path, "rb");
        if (!f || BZ2_bzread(f, text, 3) != 3 || memcmp(text, "def", 3)) __sync_add_and_fetch(&wrong, 1);
        if (f) BZ2_bzclose(f);
    }
    return unused;
}

static void together(const char *what, void *(*read)(void *))
{
    pthread_t threads[THREADS];
    wrong = 0;
    for (int k = 0; k < THREADS; ++k) pthread_create(&threads[k], NULL, read, NULL);
    for (int k = 0; k < THREADS; ++k) pthread_join(threads[k], NULL);
    printf("%s: wrong %d\n", what, wrong);
}

int main(void)
{
    close(mkstemp(gz_path));
    close(mkstemp(bz_path));
    gzFile gz = gzopen(gz_path, "wb");
    gzwrite(gz, "abc", 3);
    gzclose(gz);
    BZFILE *bz = BZ2_bzopen(bz_path, "wb");
    BZ2_bzwrite(bz, "def", 3);
    BZ2_bzclose(bz);
    together("gzip", read_gz);
    together("bzip2", read_bz);
    unlink(gz_path);
    unlink(bz_path);
    return 0;
}
