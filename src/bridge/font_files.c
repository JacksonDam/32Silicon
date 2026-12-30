#include "font_files.h"
#include "fonts.h"

#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <unistd.h>

/* Font readers of the time know the cmap formats 0, 2, 4 and 6. Geneva now has format 12 alone, so they find no character in
   it. They get its cmap with formats 4 and 6 beside it. */

static uint32_t be16(const uint8_t *p) { return (uint32_t)p[0] << 8 | p[1]; }
static uint32_t be32(const uint8_t *p) { return be16(p) << 16 | be16(p + 2); }

static void add16(CFMutableDataRef d, uint32_t v)
{
    const uint8_t b[2] = {(uint8_t)(v >> 8), (uint8_t)v};
    CFDataAppendBytes(d, b, 2);
}

static void add32(CFMutableDataRef d, uint32_t v)
{
    add16(d, v >> 16);
    add16(d, v & 0xffff);
}

static const uint8_t *only_wide(const uint8_t *cmap, size_t length)
{
    const uint8_t *wide = NULL;
    if (length < 4 || length < 4 + 8 * (size_t)be16(cmap + 2)) return NULL;
    for (uint32_t k = 0; k < be16(cmap + 2); ++k) {
        size_t at = be32(cmap + 8 + 8 * k);
        if (at + 2 > length) return NULL;
        uint32_t format = be16(cmap + at);
        if (format < 8) return NULL;
        if (format != 12) continue;
        if (at + 16 > length || be32(cmap + at + 4) > length - at || be32(cmap + at + 4) < 16) return NULL;
        if (be32(cmap + at + 12) > (be32(cmap + at + 4) - 16) / 12) return NULL;
        wide = cmap + at;
    }
    return wide;
}

static uint32_t glyph_of(const uint8_t *groups, uint32_t count, uint32_t character)
{
    for (uint32_t k = 0; k < count; ++k) {
        const uint8_t *g = groups + 12 * k;
        if (character >= be32(g) && character <= be32(g + 4)) return be32(g + 8) + character - be32(g);
    }
    return 0;
}

CFDataRef s32_old_cmap(CFDataRef cmap)
{
    const uint8_t *wide = cmap ? only_wide(CFDataGetBytePtr(cmap), (size_t)CFDataGetLength(cmap)) : NULL;
    if (!wide) return NULL;
    const uint8_t *groups = wide + 16;
    uint32_t count = be32(wide + 12), n = 0, power = 0;
    while (n < count && be32(groups + 12 * n) < 0xffff) ++n;
    uint32_t segments = n + 1, narrow = 16 + 8 * segments, roman = 10 + 2 * 256, start = 4 + 8 * 4;
    if (narrow > 0xffff) return NULL;
    while (2u << power <= segments) ++power;

    CFMutableDataRef d = CFDataCreateMutable(NULL, 0);
    add16(d, 0);
    add16(d, 4);
    const uint32_t subtables[4][3] = {{0, 3, start}, {0, 4, start + narrow + roman}, {1, 0, start + narrow}, {3, 1, start}};
    for (int k = 0; k < 4; ++k) {
        add16(d, subtables[k][0]);
        add16(d, subtables[k][1]);
        add32(d, subtables[k][2]);
    }

    add16(d, 4);
    add16(d, narrow);
    add16(d, 0);
    add16(d, 2 * segments);
    add16(d, 2u << power);
    add16(d, power);
    add16(d, 2 * segments - (2u << power));
    for (uint32_t k = 0; k < n; ++k) {
        uint32_t last = be32(groups + 12 * k + 4);
        add16(d, last < 0xffff ? last : 0xfffe);
    }
    add16(d, 0xffff);
    add16(d, 0);
    for (uint32_t k = 0; k < n; ++k) add16(d, be32(groups + 12 * k));
    add16(d, 0xffff);
    for (uint32_t k = 0; k < n; ++k) add16(d, be32(groups + 12 * k + 8) - be32(groups + 12 * k));
    add16(d, 1);
    for (uint32_t k = 0; k < segments; ++k) add16(d, 0);

    add16(d, 6);
    add16(d, roman);
    add16(d, 0);
    add16(d, 0);
    add16(d, 256);
    const UniChar *characters = s32_mac_roman();
    for (int k = 0; k < 256; ++k) add16(d, glyph_of(groups, count, characters[k]));
    CFDataAppendBytes(d, wide, be32(wide + 4));
    return d;
}

static uint32_t sum(const uint8_t *p, size_t size)
{
    uint32_t total = 0;
    for (size_t k = 0; k < size; ++k) total += (uint32_t)p[k] << (24 - 8 * (k & 3));
    return total;
}

static void put32(uint8_t *p, uint32_t v)
{
    for (int k = 0; k < 4; ++k) p[k] = (uint8_t)(v >> (24 - 8 * k));
}

/* the font with its new cmap at the end, NULL if it needs none */
static CFDataRef with_old_cmap(const uint8_t *p, size_t size)
{
    size_t entry = 0, head = 0;
    if (size < 12 || (be32(p) != 0x00010000 && be32(p) != 'true') || size < 12 + 16 * (size_t)be16(p + 4)) return NULL;
    for (uint32_t k = 0; k < be16(p + 4); ++k) {
        size_t e = 12 + 16 * (size_t)k;
        if ((uint64_t)be32(p + e + 8) + be32(p + e + 12) > size) return NULL;
        if (be32(p + e) == 'cmap') entry = e;
        if (be32(p + e) == 'head' && be32(p + e + 12) >= 12) head = be32(p + e + 8);
    }
    if (!entry || !head) return NULL;
    CFDataRef old = CFDataCreate(NULL, p + be32(p + entry + 8), (CFIndex)be32(p + entry + 12));
    CFDataRef cmap = s32_old_cmap(old);
    CFRelease(old);
    if (!cmap) return NULL;
    size_t length = (size_t)CFDataGetLength(cmap), start = (size + 3) & ~(size_t)3;
    CFMutableDataRef made = CFDataCreateMutable(NULL, 0);
    CFDataAppendBytes(made, p, (CFIndex)size);
    CFDataSetLength(made, (CFIndex)((start + length + 3) & ~(size_t)3));
    uint8_t *q = CFDataGetMutableBytePtr(made);
    memcpy(q + start, CFDataGetBytePtr(cmap), length);
    CFRelease(cmap);
    put32(q + entry + 4, sum(q + start, length));
    put32(q + entry + 8, (uint32_t)start);
    put32(q + entry + 12, (uint32_t)length);
    put32(q + head + 8, 0);
    put32(q + head + 8, 0xb1b0afba - sum(q, (size_t)CFDataGetLength(made)));
    return made;
}

static int write_file(const char *path, CFDataRef data, const struct stat *like)
{
    char temporary[PATH_MAX];
    if ((size_t)snprintf(temporary, sizeof(temporary), "%s.XXXXXX", path) >= sizeof(temporary)) return 0;
    int fd = mkstemp(temporary);
    if (fd < 0) return 0;
    const struct timeval times[2] = {{like->st_mtimespec.tv_sec, 0}, {like->st_mtimespec.tv_sec, 0}};
    int ok = write(fd, CFDataGetBytePtr(data), (size_t)CFDataGetLength(data)) == (ssize_t)CFDataGetLength(data);
    ok = futimes(fd, times) == 0 && ok;
    ok = close(fd) == 0 && ok;
    if (ok && rename(temporary, path) == 0) return 1;
    unlink(temporary);
    return 0;
}

static struct { char *copy, *font; } *copies;
static int copy_count;
static pthread_mutex_t copies_lock = PTHREAD_MUTEX_INITIALIZER;

static void remember(const char *copy, const char *font)
{
    char real[PATH_MAX];
    int k = 0;
    if (!realpath(copy, real)) return;
    pthread_mutex_lock(&copies_lock);
    while (k < copy_count && strcmp(copies[k].copy, real)) ++k;
    if (k == copy_count) {
        copies = realloc(copies, (size_t)(copy_count + 1) * sizeof(*copies));
        copies[copy_count].copy = strdup(real);
        copies[copy_count++].font = strdup(font);
    }
    pthread_mutex_unlock(&copies_lock);
}

void s32_real_font(char *path, size_t size)
{
    char real[PATH_MAX];
    pthread_mutex_lock(&copies_lock);
    if (copy_count && realpath(path, real))
        for (int k = 0; k < copy_count; ++k)
            if (!strcmp(copies[k].copy, real)) strlcpy(path, copies[k].font, size);
    pthread_mutex_unlock(&copies_lock);
}

/* The copy stays among the temporary files of this Mac's user and is made anew when the font changes. */
void s32_font_file(char *path, size_t size)
{
    struct stat st, made;
    const char *tmp = getenv("TMPDIR"), *name = strrchr(path, '/');
    char folder[PATH_MAX], copy[PATH_MAX];
    if (!name || strstr(name, ".ttf") == NULL || stat(path, &st) != 0) return;
    if (!tmp || !*tmp) tmp = "/tmp";
    uint32_t hash = 2166136261u;
    for (const char *p = path; *p; ++p) hash = (hash ^ (uint8_t)*p) * 16777619u;
    snprintf(folder, sizeof(folder), "%s%s32Silicon", tmp, tmp[strlen(tmp) - 1] == '/' ? "" : "/");
    if ((size_t)snprintf(copy, sizeof(copy), "%s/Fonts-%08x%s", folder, hash, name) >= sizeof(copy)) return;
    if (stat(copy, &made) != 0 || made.st_mtimespec.tv_sec != st.st_mtimespec.tv_sec) {
        int fd = open(path, O_RDONLY | O_CLOEXEC);
        void *font = fd >= 0 && st.st_size > 0 ? mmap(NULL, (size_t)st.st_size, PROT_READ, MAP_PRIVATE, fd, 0) : MAP_FAILED;
        if (fd >= 0) close(fd);
        if (font == MAP_FAILED) return;
        CFDataRef data = with_old_cmap(font, (size_t)st.st_size);
        munmap(font, (size_t)st.st_size);
        if (!data) return;
        mkdir(folder, 0700);
        *strrchr(copy, '/') = '\0';
        mkdir(copy, 0700);
        strlcat(copy, name, sizeof(copy));
        int ok = write_file(copy, data, &st);
        CFRelease(data);
        if (!ok) return;
    }
    remember(copy, path);
    strlcpy(path, copy, size);
}
