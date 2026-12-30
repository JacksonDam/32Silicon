// sdk: 10.6
// link: $SDK/usr/lib/libsqlite3.0.dylib
#include <dlfcn.h>
#include <sqlite3.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static int row(void *prefix, int columns, char **values, char **names)
{
    int k;
    printf("%s", (char *)prefix);
    for (k = 0; k < columns; ++k) printf(" %s=%s", names[k], values[k] ? values[k] : "NULL");
    printf("\n");
    return 0;
}

static void twice(sqlite3_context *context, int count, sqlite3_value **values)
{
    (void)count;
    sqlite3_result_double(context, 2 * sqlite3_value_double(values[0]));
}

int main(void)
{
    char path[] = "/tmp/s32_sqlite.XXXXXX", *message = NULL;
    sqlite3 *db;
    sqlite3_stmt *insert;
    int k, status;
    const char *const words[] = {"quartz", "jukebox", "zephyr"};
    close(mkstemp(path));
    printf("open %d\n", sqlite3_open(path, &db));
    printf("create %d\n", sqlite3_exec(db, "create table words(word text primary key, score integer, share real)", NULL, NULL, &message));
    printf("prepare %d\n", sqlite3_prepare_v2(db, "insert into words values(?, ?, ?)", -1, &insert, NULL));
    for (k = 0; k < 3; ++k) {
        sqlite3_bind_text(insert, 1, words[k], -1, SQLITE_TRANSIENT);
        sqlite3_bind_int64(insert, 2, 10000000000LL + k);
        sqlite3_bind_double(insert, 3, k / 4.0);
        status = sqlite3_step(insert);
        printf("insert %d, row %lld\n", status, (long long)sqlite3_last_insert_rowid(db));
        sqlite3_reset(insert);
    }
    sqlite3_finalize(insert);
    printf("close %d\n", sqlite3_close(db));

    printf("open again %d\n", sqlite3_open_v2(path, &db, SQLITE_OPEN_READONLY, NULL));
    printf("function %d\n", sqlite3_create_function(db, "twice", 1, SQLITE_UTF8, NULL, twice, NULL, NULL));
    printf("select %d\n", sqlite3_exec(db, "select word, score, twice(share) as doubled from words order by word", row, "found", &message));
    printf("write %d", sqlite3_exec(db, "delete from words", NULL, NULL, &message));
    printf(" (%s)\n", message);
    sqlite3_free(message);
    printf("close %d\n", sqlite3_close(db));
    unlink(path);
    printf("by its short name: %s\n", dlsym(dlopen("/usr/lib/libsqlite3.dylib", RTLD_LAZY), "sqlite3_exec") == (void *)sqlite3_exec ? "the same" : "another");
    return 0;
}
