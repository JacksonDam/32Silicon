#include "bridge.h"
#include "../ending.h"
#include "format.h"
#include "../log.h"
#include "../fork_locks.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

enum { GUEST_FILE_SIZE = 88, MAX_FILES = 4096, FILE_SLOT_CELL = 28 };

struct file_slot {
    uint32_t guest;
    FILE *host;
};

static struct file_slot files[MAX_FILES];
static unsigned files_end;
static pthread_mutex_t files_lock = PTHREAD_MUTEX_INITIALIZER;
static uint32_t std_files;

static void init_guest_file(uint32_t address, int fd)
{
    memset(g2h(address), 0, GUEST_FILE_SIZE);
    gw16(address + 12, 0x0008 | 0x0010);
    gw16(address + 14, (uint16_t)fd);
}

static void init_sF(uint32_t address)
{
    std_files = address;
    init_guest_file(address, 0);
    init_guest_file(address + GUEST_FILE_SIZE, 1);
    init_guest_file(address + 2 * GUEST_FILE_SIZE, 2);
}

static uint32_t std_file(int index)
{
    if (!std_files) bridge_resolve("___sF", NULL, 0);
    return std_files + (uint32_t)index * GUEST_FILE_SIZE;
}

static void init_stdinp(uint32_t address) { gw32(address, std_file(0)); }
static void init_stdoutp(uint32_t address) { gw32(address, std_file(1)); }
static void init_stderrp(uint32_t address) { gw32(address, std_file(2)); }

static int readable(uint32_t address)
{
    int prot = gmem_page_prot(address);
    return prot >= 0 && (prot & GPROT_R);
}

static uint32_t slot_hint(uint32_t guest)
{
    if (!readable(guest + FILE_SLOT_CELL) || !readable(guest + FILE_SLOT_CELL + 3)) return 0;
    uint32_t slot = gr32(guest + FILE_SLOT_CELL);
    return slot <= MAX_FILES ? slot : 0;
}

static int slot_locked(uint32_t guest)
{
    uint32_t slot = slot_hint(guest);
    if (slot && files[slot - 1].guest == guest) return (int)slot - 1;
    for (unsigned k = 0; k < files_end; ++k) {
        if (files[k].guest == guest) return (int)k;
    }
    return -1;
}

FILE *bridge_host_file(uint32_t guest)
{
    if (!guest) return NULL;
    if (std_files && guest >= std_files && guest < std_files + 3 * GUEST_FILE_SIZE) {
        uint32_t index = (guest - std_files) / GUEST_FILE_SIZE;
        return index == 0 ? stdin : index == 1 ? stdout : stderr;
    }
    uint32_t slot = slot_hint(guest);
    if (slot) {
        struct file_slot *s = &files[slot - 1];
        if (__atomic_load_n(&s->guest, __ATOMIC_ACQUIRE) == guest) {
            FILE *host = __atomic_load_n(&s->host, __ATOMIC_RELAXED);
            if (host) return host;
        }
    }
    s32_lock(&files_lock);
    int k = slot_locked(guest);
    FILE *host = k >= 0 ? files[k].host : NULL;
    s32_unlock(&files_lock);
    return host;
}

uint32_t bridge_guest_file(FILE *host)
{
    if (!host) return 0;
    if (host == stdin) return std_file(0);
    if (host == stdout) return std_file(1);
    if (host == stderr) return std_file(2);
    s32_lock(&files_lock);
    for (unsigned k = 0; k < files_end; ++k) {
        if (files[k].host == host) {
            uint32_t g = files[k].guest;
            s32_unlock(&files_lock);
            return g;
        }
    }
    uint32_t guest = gcalloc(1, GUEST_FILE_SIZE);
    if (guest) {
        init_guest_file(guest, fileno(host));
        for (unsigned k = 0; k < MAX_FILES; ++k) {
            if (!files[k].guest) {
                gw32(guest + FILE_SLOT_CELL, k + 1);
                __atomic_store_n(&files[k].host, host, __ATOMIC_RELAXED);
                __atomic_store_n(&files[k].guest, guest, __ATOMIC_RELEASE);
                if (k >= files_end) files_end = k + 1;
                break;
            }
        }
    }
    s32_unlock(&files_lock);
    return guest;
}

/* What the program has written but not flushed. A file that another thread uses right now is left alone: it may wait there for long. */
void bridge_flush_files(void)
{
    s32_lock(&files_lock);
    for (unsigned k = 0; k < files_end; ++k) {
        FILE *host = files[k].guest ? files[k].host : NULL;
        if (!host || ftrylockfile(host) != 0) continue;
        fflush(host);
        funlockfile(host);
    }
    s32_unlock(&files_lock);
}

/* Before the host file is closed: another thread may be given the same FILE at once. */
static void forget_file(uint32_t guest)
{
    s32_lock(&files_lock);
    int k = slot_locked(guest);
    if (k >= 0) {
        __atomic_store_n(&files[k].guest, 0, __ATOMIC_RELEASE);
        __atomic_store_n(&files[k].host, NULL, __ATOMIC_RELAXED);
    }
    s32_unlock(&files_lock);
    gfree(guest);
}

static FILE *FP(struct gcall *c, unsigned index)
{
    FILE *f = bridge_host_file(A(c, index));
    if (!f) s32_warn("%s on an unknown FILE 0x%08x", bridge_current_name(c), A(c, index));
    return f;
}

static void set_errno_if(int failed)
{
    if (failed) guest_set_errno(errno);
}

BRIDGE(b_fopen)
{
    FILE *f = fopen((strpbrk(AS(c, 1), "wa") ? s32_new_file : s32_read_file)(AS(c, 0)), AS(c, 1));
    if (!f && strpbrk(AS(c, 1), "wa+")) s32_note_refused(AS(c, 0));
    if (!f) s32_note_missing(AS(c, 0));
    else s32_end_opened(AS(c, 0), strpbrk(AS(c, 1), "wa+") != NULL);
    set_errno_if(!f);
    R32(c, bridge_guest_file(f));
}
BRIDGE(b_fdopen)
{
    FILE *f = fdopen((int)A(c, 0), AS(c, 1));
    set_errno_if(!f);
    R32(c, bridge_guest_file(f));
}
BRIDGE(b_freopen)
{
    FILE *old = FP(c, 2);
    FILE *f = old ? freopen((strpbrk(AS(c, 1), "wa") ? s32_new_file : s32_read_file)(AS(c, 0)), AS(c, 1), old) : NULL;
    if (!f) s32_note_missing(AS(c, 0));
    set_errno_if(!f);
    R32(c, f ? A(c, 2) : 0);
}
BRIDGE(b_tmpfile) { R32(c, bridge_guest_file(tmpfile())); }
BRIDGE(b_popen)
{
    char *prepared = s32_shell_command(AS(c, 0));
    FILE *f = popen(prepared ? prepared : AS(c, 0), AS(c, 1));
    set_errno_if(!f);
    free(prepared);
    R32(c, bridge_guest_file(f));
}
BRIDGE(b_fclose)
{
    FILE *f = FP(c, 0);
    if (!f) {
        R32(c, (uint32_t)EOF);
        return;
    }
    if (f != stdin && f != stdout && f != stderr) forget_file(A(c, 0));
    int r = fclose(f);
    set_errno_if(r != 0);
    R32(c, (uint32_t)r);
}
BRIDGE(b_pclose)
{
    FILE *f = FP(c, 0);
    if (f) forget_file(A(c, 0));
    int r = f ? pclose(f) : -1;
    R32(c, (uint32_t)r);
}
BRIDGE(b_fread)
{
    FILE *f = FP(c, 3);
    size_t count = f && A(c, 1) && A(c, 2) ? fread(AP(c, 0), A(c, 1), A(c, 2), f) : 0;
    set_errno_if(f && A(c, 1) && count < A(c, 2) && ferror(f));
    R32(c, (uint32_t)count);
}
BRIDGE(b_fwrite)
{
    FILE *f = FP(c, 3);
    size_t count = f && A(c, 1) && A(c, 2) ? fwrite(AP(c, 0), A(c, 1), A(c, 2), f) : 0;
    set_errno_if(f && A(c, 1) && count < A(c, 2));
    R32(c, (uint32_t)count);
}
BRIDGE(b_fgets)
{
    FILE *f = FP(c, 2);
    R32(c, f && fgets(AP(c, 0), (int)A(c, 1), f) ? A(c, 0) : 0);
}
BRIDGE(b_fputs) { FILE *f = FP(c, 1); R32(c, f ? (uint32_t)fputs(AS(c, 0), f) : (uint32_t)EOF); }
BRIDGE(b_fputc) { FILE *f = FP(c, 1); R32(c, f ? (uint32_t)fputc((int)A(c, 0), f) : (uint32_t)EOF); }
BRIDGE(b_fgetc) { FILE *f = FP(c, 0); R32(c, f ? (uint32_t)fgetc(f) : (uint32_t)EOF); }
BRIDGE(b_ungetc) { FILE *f = FP(c, 1); R32(c, f ? (uint32_t)ungetc((int)A(c, 0), f) : (uint32_t)EOF); }
BRIDGE(b_putchar) { R32(c, (uint32_t)putchar((int)A(c, 0))); }
BRIDGE(b_getchar) { R32(c, (uint32_t)getchar()); }
BRIDGE(b_puts) { R32(c, (uint32_t)puts(A(c, 0) ? AS(c, 0) : "(null)")); }
BRIDGE(b_fflush)
{
    FILE *f = A(c, 0) ? FP(c, 0) : NULL;
    int r = f || !A(c, 0) ? fflush(f) : EOF;
    set_errno_if(r != 0);
    R32(c, (uint32_t)r);
}
BRIDGE(b_fseek)
{
    FILE *f = FP(c, 0);
    int r = f ? fseeko(f, (off_t)(int32_t)A(c, 1), (int)A(c, 2)) : -1;
    set_errno_if(r != 0);
    R32(c, (uint32_t)r);
}
BRIDGE(b_fseeko)
{
    FILE *f = FP(c, 0);
    int r = f ? fseeko(f, (off_t)AQ(c, 1), (int)A(c, 3)) : -1;
    set_errno_if(r != 0);
    R32(c, (uint32_t)r);
}
BRIDGE(b_ftell)
{
    FILE *f = FP(c, 0);
    off_t r = f ? ftello(f) : -1;
    if (r > INT32_MAX) {
        guest_set_errno(EOVERFLOW);
        r = -1;
    }
    R32(c, (uint32_t)(int32_t)r);
}
BRIDGE(b_ftello) { FILE *f = FP(c, 0); R64(c, (uint64_t)(f ? ftello(f) : -1)); }
BRIDGE(b_rewind) { FILE *f = FP(c, 0); if (f) rewind(f); }
BRIDGE(b_feof) { FILE *f = FP(c, 0); R32(c, f ? (uint32_t)feof(f) : 0); }
BRIDGE(b_ferror) { FILE *f = FP(c, 0); R32(c, f ? (uint32_t)ferror(f) : 1); }
BRIDGE(b_clearerr) { FILE *f = FP(c, 0); if (f) clearerr(f); }
BRIDGE(b_fileno) { FILE *f = FP(c, 0); R32(c, f ? (uint32_t)fileno(f) : (uint32_t)-1); }
BRIDGE(b_setvbuf)
{
    FILE *f = FP(c, 0);
    R32(c, f ? (uint32_t)setvbuf(f, AP(c, 1), (int)A(c, 2), A(c, 3)) : (uint32_t)-1);
}
BRIDGE(b_setbuf) { FILE *f = FP(c, 0); if (f) setvbuf(f, AP(c, 1), AP(c, 1) ? _IOFBF : _IONBF, BUFSIZ); }
BRIDGE(b_setlinebuf) { FILE *f = FP(c, 0); if (f) setvbuf(f, NULL, _IOLBF, 0); }
BRIDGE(b_fgetpos)
{
    FILE *f = FP(c, 0);
    off_t r = f ? ftello(f) : -1;
    if (r >= 0) gw64(A(c, 1), (uint64_t)r);
    R32(c, r >= 0 ? 0 : (uint32_t)-1);
}
BRIDGE(b_fsetpos)
{
    FILE *f = FP(c, 0);
    R32(c, f ? (uint32_t)fseeko(f, (off_t)gr64(A(c, 1)), SEEK_SET) : (uint32_t)-1);
}
BRIDGE(b_sinit) { (void)c; }
BRIDGE(b_srget)
{
    FILE *f = FP(c, 0);
    gw32(A(c, 0) + 4, 0);
    R32(c, f ? (uint32_t)getc(f) : (uint32_t)EOF);
}
BRIDGE(b_swbuf)
{
    FILE *f = FP(c, 1);
    gw32(A(c, 1) + 8, 0);
    R32(c, f ? (uint32_t)putc((int)A(c, 0), f) : (uint32_t)EOF);
}

static void guest_getdelim(struct gcall *c, int delimiter, unsigned stream_index)
{
    FILE *f = FP(c, stream_index);
    if (!f) {
        R32(c, (uint32_t)-1);
        return;
    }
    char *line = NULL;
    size_t capacity = 0;
    ssize_t n = getdelim(&line, &capacity, delimiter, f);
    if (n < 0) {
        free(line);
        R32(c, (uint32_t)-1);
        return;
    }
    uint32_t cell = A(c, 0), size_cell = A(c, 1);
    uint32_t buffer = gr32(cell);
    uint32_t have = gr32(size_cell);
    if (!buffer || have < (uint32_t)n + 1) {
        uint32_t want = (uint32_t)n + 1 < 120 ? 120 : (uint32_t)n + 1;
        buffer = grealloc(buffer, want);
        gw32(cell, buffer);
        gw32(size_cell, want);
    }
    memcpy(g2h(buffer), line, (size_t)n + 1);
    free(line);
    R32(c, (uint32_t)n);
}

BRIDGE(b_getline) { guest_getdelim(c, '\n', 2); }
BRIDGE(b_getdelim)
{
    uint32_t args[3] = {A(c, 0), A(c, 1), A(c, 3)};
    struct gcall inner = *c;
    inner.args = args;
    guest_getdelim(&inner, (int)A(c, 2), 2);
    c->eax = inner.eax;
}

BRIDGE(b_perror)
{
    const char *s = AS(c, 0);
    int e = guest_errno_value();
    fflush(stdout);
    if (s && *s) fprintf(stderr, "%s: %s\n", s, strerror(e));
    else fprintf(stderr, "%s\n", strerror(e));
}
BRIDGE(b_remove) { int r = remove(s32_system_file(AS(c, 0))); set_errno_if(r != 0); R32(c, (uint32_t)r); }
BRIDGE(b_rename) { int r = rename(s32_system_file(AS(c, 0)), s32_new_file(AS(c, 1))); set_errno_if(r != 0); R32(c, (uint32_t)r); }
static int make_temporary(char *name, int folder)
{
    char path[PATH_MAX];
    if (strlcpy(path, s32_new_file(name), sizeof(path)) >= sizeof(path)) return errno = ENAMETOOLONG, -1;
    int r = folder ? (mkdtemp(path) ? 0 : -1) : mkstemp(path);
    for (char *to = name + strlen(name), *from = path + strlen(path); to > name && to[-1] == 'X';) *--to = *--from;
    return r;
}
BRIDGE(b_mkstemp) { int r = make_temporary(AP(c, 0), 0); set_errno_if(r < 0); R32(c, (uint32_t)r); }
BRIDGE(b_mkdtemp) { int r = make_temporary(AP(c, 0), 1); set_errno_if(r < 0); R32(c, r ? 0 : A(c, 0)); }

static void write_formatted(FILE *f, const char *text, size_t length, struct gcall *c)
{
    if (!f) {
        R32(c, (uint32_t)-1);
        return;
    }
    size_t written = fwrite(text, 1, length, f);
    R32(c, written == length ? (uint32_t)length : (uint32_t)-1);
}

#define FORMAT_INTO(text, length, format, va)                       \
    struct s32_buffer text##_buffer;                                \
    s32_buffer_init(&text##_buffer);                                \
    s32_format(&text##_buffer, format, va);                         \
    const char *text = text##_buffer.data;                          \
    size_t length = text##_buffer.length

BRIDGE(b_printf)
{
    struct gva va = {c->sp + 8};
    FORMAT_INTO(text, length, AS(c, 0), &va);
    write_formatted(stdout, text, length, c);
    s32_buffer_free(&text_buffer);
}
BRIDGE(b_vprintf)
{
    struct gva va = {A(c, 1)};
    FORMAT_INTO(text, length, AS(c, 0), &va);
    write_formatted(stdout, text, length, c);
    s32_buffer_free(&text_buffer);
}
BRIDGE(b_fprintf)
{
    struct gva va = {c->sp + 12};
    FILE *f = FP(c, 0);
    FORMAT_INTO(text, length, AS(c, 1), &va);
    write_formatted(f, text, length, c);
    s32_buffer_free(&text_buffer);
}
BRIDGE(b_vfprintf)
{
    struct gva va = {A(c, 2)};
    FILE *f = FP(c, 0);
    FORMAT_INTO(text, length, AS(c, 1), &va);
    write_formatted(f, text, length, c);
    s32_buffer_free(&text_buffer);
}
BRIDGE(b_dprintf)
{
    struct gva va = {c->sp + 12};
    FORMAT_INTO(text, length, AS(c, 1), &va);
    R32(c, (uint32_t)write((int)A(c, 0), text, length));
    s32_buffer_free(&text_buffer);
}

BRIDGE(b_vdprintf)
{
    struct gva va = {A(c, 2)};
    FORMAT_INTO(text, length, AS(c, 1), &va);
    R32(c, (uint32_t)write((int)A(c, 0), text, length));
    s32_buffer_free(&text_buffer);
}

static void store_bounded(uint32_t destination, uint32_t size, const char *text, size_t length)
{
    if (!destination || !size) return;
    size_t n = length < size - 1 ? length : size - 1;
    memcpy(g2h(destination), text, n);
    gw8(destination + (uint32_t)n, 0);
}

BRIDGE(b_sprintf)
{
    struct gva va = {c->sp + 12};
    FORMAT_INTO(text, length, AS(c, 1), &va);
    memcpy(AP(c, 0), text, length + 1);
    R32(c, (uint32_t)length);
    s32_buffer_free(&text_buffer);
}
BRIDGE(b_vsprintf)
{
    struct gva va = {A(c, 2)};
    FORMAT_INTO(text, length, AS(c, 1), &va);
    memcpy(AP(c, 0), text, length + 1);
    R32(c, (uint32_t)length);
    s32_buffer_free(&text_buffer);
}
BRIDGE(b_snprintf)
{
    struct gva va = {c->sp + 16};
    FORMAT_INTO(text, length, AS(c, 2), &va);
    store_bounded(A(c, 0), A(c, 1), text, length);
    R32(c, (uint32_t)length);
    s32_buffer_free(&text_buffer);
}
BRIDGE(b_vsnprintf)
{
    struct gva va = {A(c, 3)};
    FORMAT_INTO(text, length, AS(c, 2), &va);
    store_bounded(A(c, 0), A(c, 1), text, length);
    R32(c, (uint32_t)length);
    s32_buffer_free(&text_buffer);
}
BRIDGE(b_sprintf_chk)
{
    struct gva va = {c->sp + 20};
    FORMAT_INTO(text, length, AS(c, 3), &va);
    memcpy(AP(c, 0), text, length + 1);
    R32(c, (uint32_t)length);
    s32_buffer_free(&text_buffer);
}
BRIDGE(b_snprintf_chk)
{
    struct gva va = {c->sp + 24};
    FORMAT_INTO(text, length, AS(c, 4), &va);
    store_bounded(A(c, 0), A(c, 1), text, length);
    R32(c, (uint32_t)length);
    s32_buffer_free(&text_buffer);
}
BRIDGE(b_vsprintf_chk)
{
    struct gva va = {A(c, 4)};
    FORMAT_INTO(text, length, AS(c, 3), &va);
    memcpy(AP(c, 0), text, length + 1);
    R32(c, (uint32_t)length);
    s32_buffer_free(&text_buffer);
}
BRIDGE(b_vsnprintf_chk)
{
    struct gva va = {A(c, 5)};
    FORMAT_INTO(text, length, AS(c, 4), &va);
    store_bounded(A(c, 0), A(c, 1), text, length);
    R32(c, (uint32_t)length);
    s32_buffer_free(&text_buffer);
}
BRIDGE(b_asprintf)
{
    struct gva va = {c->sp + 12};
    FORMAT_INTO(text, length, AS(c, 1), &va);
    uint32_t p = gmemdup(text, length + 1);
    gw32(A(c, 0), p);
    R32(c, p ? (uint32_t)length : (uint32_t)-1);
    s32_buffer_free(&text_buffer);
}
BRIDGE(b_vasprintf)
{
    struct gva va = {A(c, 2)};
    FORMAT_INTO(text, length, AS(c, 1), &va);
    uint32_t p = gmemdup(text, length + 1);
    gw32(A(c, 0), p);
    R32(c, p ? (uint32_t)length : (uint32_t)-1);
    s32_buffer_free(&text_buffer);
}

BRIDGE(b_sscanf)
{
    struct gva va = {c->sp + 12};
    R32(c, (uint32_t)s32_scan_string(AS(c, 0), AS(c, 1), &va));
}
BRIDGE(b_vsscanf)
{
    struct gva va = {A(c, 2)};
    R32(c, (uint32_t)s32_scan_string(AS(c, 0), AS(c, 1), &va));
}
BRIDGE(b_fscanf)
{
    struct gva va = {c->sp + 12};
    FILE *f = FP(c, 0);
    R32(c, f ? (uint32_t)s32_scan_file(f, AS(c, 1), &va) : (uint32_t)EOF);
}
BRIDGE(b_vfscanf)
{
    struct gva va = {A(c, 2)};
    FILE *f = FP(c, 0);
    R32(c, f ? (uint32_t)s32_scan_file(f, AS(c, 1), &va) : (uint32_t)EOF);
}
BRIDGE(b_scanf)
{
    struct gva va = {c->sp + 8};
    R32(c, (uint32_t)s32_scan_file(stdin, AS(c, 0), &va));
}

enum {
    Z_BITS = 16,
    Z_INIT_BITS = 9,
    Z_CLEAR = 256,
    Z_FIRST = 257,
    Z_HASH = 1 << 18,
    Z_IO = 8192,
    Z_CHECK_GAP = 10000,
};

struct zstream {
    int fd;
    int writing;
    int started;
    int failed;
    int maxbits;
    int block;
    int n_bits;
    int clear_flg;
    uint32_t maxcode;
    uint32_t maxmaxcode;
    uint32_t free_ent;
    uint8_t buf[Z_BITS];
    int offset;
    int size;
    int32_t ent;
    uint64_t in_count;
    uint64_t bytes_out;
    uint64_t checkpoint;
    uint64_t ratio;
    uint32_t *keys;
    uint16_t *codes;
    uint16_t *prefix;
    uint8_t *suffix;
    uint8_t *stack;
    int stack_len;
    int32_t oldcode;
    uint8_t finchar;
    int eof;
    uint8_t io[Z_IO];
    size_t io_len;
    size_t io_pos;
};

static void z_fail(struct zstream *z, int error)
{
    z->failed = 1;
    errno = error;
    guest_set_errno(error);
}

static int z_flush_io(struct zstream *z)
{
    size_t done = 0;
    while (done < z->io_len) {
        ssize_t n = write(z->fd, z->io + done, z->io_len - done);
        if (n <= 0) {
            z_fail(z, n < 0 ? errno : EIO);
            return -1;
        }
        done += (size_t)n;
    }
    z->io_len = 0;
    return 0;
}

static int z_put(struct zstream *z, const uint8_t *bytes, size_t length)
{
    z->bytes_out += length;
    for (size_t k = 0; k < length; ++k) {
        if (z->io_len == Z_IO && z_flush_io(z)) return -1;
        z->io[z->io_len++] = bytes[k];
    }
    return 0;
}

static uint32_t z_maxcode(const struct zstream *z)
{
    return z->n_bits == z->maxbits ? z->maxmaxcode : (1u << z->n_bits) - 1;
}

static int z_output(struct zstream *z, int32_t code)
{
    if (code < 0) {
        if (z->offset > 0 && z_put(z, z->buf, (size_t)(z->offset + 7) / 8)) return -1;
        z->offset = 0;
        return 0;
    }
    uint8_t *bp = z->buf + (z->offset >> 3);
    int shift = z->offset & 7, bits = z->n_bits - (8 - shift);
    uint32_t rest = (uint32_t)code;
    *bp = (uint8_t)((*bp & ((1u << shift) - 1)) | (rest << shift));
    ++bp;
    rest >>= 8 - shift;
    if (bits >= 8) {
        *bp++ = (uint8_t)rest;
        rest >>= 8;
        bits -= 8;
    }
    if (bits > 0) *bp = (uint8_t)rest;
    z->offset += z->n_bits;
    if (z->offset == z->n_bits * 8) {
        if (z_put(z, z->buf, (size_t)z->n_bits)) return -1;
        z->offset = 0;
    }
    if (z->free_ent > z->maxcode || z->clear_flg) {
        if (z->offset > 0 && z_put(z, z->buf, (size_t)z->n_bits)) return -1;
        z->offset = 0;
        if (z->clear_flg) {
            z->n_bits = Z_INIT_BITS;
            z->maxcode = (1u << Z_INIT_BITS) - 1;
            z->clear_flg = 0;
        } else {
            ++z->n_bits;
            z->maxcode = z_maxcode(z);
        }
    }
    return 0;
}

static int z_start_writing(struct zstream *z)
{
    if (z->started) return 0;
    z->started = 1;
    uint8_t header[3] = {0x1f, 0x9d, (uint8_t)(0x80 | z->maxbits)};
    return z_put(z, header, sizeof(header));
}

static int z_write(void *cookie, const char *data, int length)
{
    struct zstream *z = cookie;
    if (z->failed || z_start_writing(z)) return -1;
    for (int k = 0; k < length; ++k) {
        uint8_t byte = (uint8_t)data[k];
        ++z->in_count;
        if (z->ent < 0) {
            z->ent = byte;
            continue;
        }
        uint32_t key = ((uint32_t)byte << 16 | (uint32_t)z->ent) + 1;
        uint32_t slot = (key * 2654435761u) >> (32 - 18);
        while (z->keys[slot] && z->keys[slot] != key) slot = (slot + 1) & (Z_HASH - 1);
        if (z->keys[slot]) {
            z->ent = z->codes[slot];
            continue;
        }
        if (z_output(z, z->ent)) return -1;
        z->ent = byte;
        if (z->free_ent < z->maxmaxcode) {
            z->keys[slot] = key;
            z->codes[slot] = (uint16_t)z->free_ent++;
        } else if (z->block && z->in_count >= z->checkpoint) {
            z->checkpoint = z->in_count + Z_CHECK_GAP;
            uint64_t ratio = z->in_count > 0x007fffff ? (z->bytes_out >> 8 ? z->in_count / (z->bytes_out >> 8) : 0x7fffffff)
                                                       : (z->in_count << 8) / z->bytes_out;
            if (ratio > z->ratio) {
                z->ratio = ratio;
            } else {
                z->ratio = 0;
                memset(z->keys, 0, Z_HASH * sizeof(*z->keys));
                z->free_ent = Z_FIRST;
                z->clear_flg = 1;
                if (z_output(z, Z_CLEAR)) return -1;
            }
        }
    }
    return length;
}

static int z_fill(struct zstream *z, uint8_t *out, int length)
{
    int got = 0;
    while (got < length) {
        if (z->io_pos == z->io_len) {
            ssize_t n = read(z->fd, z->io, Z_IO);
            if (n < 0) {
                z_fail(z, errno);
                return -1;
            }
            if (!n) break;
            z->io_len = (size_t)n;
            z->io_pos = 0;
        }
        out[got++] = z->io[z->io_pos++];
    }
    return got;
}

static int32_t z_getcode(struct zstream *z)
{
    if (z->clear_flg || z->offset >= z->size || z->free_ent > z->maxcode) {
        if (z->free_ent > z->maxcode) {
            ++z->n_bits;
            z->maxcode = z_maxcode(z);
        }
        if (z->clear_flg) {
            z->n_bits = Z_INIT_BITS;
            z->maxcode = (1u << Z_INIT_BITS) - 1;
            z->clear_flg = 0;
        }
        int got = z_fill(z, z->buf, z->n_bits);
        if (got <= 0) return -1;
        z->offset = 0;
        z->size = got * 8 - (z->n_bits - 1);
    }
    uint32_t code = 0;
    for (int k = 0; k < z->n_bits; ++k) {
        int bit = z->offset + k;
        code |= (uint32_t)((z->buf[bit >> 3] >> (bit & 7)) & 1) << k;
    }
    z->offset += z->n_bits;
    return (int32_t)code;
}

static int z_start_reading(struct zstream *z)
{
    uint8_t header[3];
    if (z_fill(z, header, 3) != 3 || header[0] != 0x1f || header[1] != 0x9d || (header[2] & 0x1f) > Z_BITS) {
        if (!z->failed) z_fail(z, EFTYPE);
        return -1;
    }
    z->started = 1;
    z->maxbits = header[2] & 0x1f;
    z->block = (header[2] & 0x80) != 0;
    z->maxmaxcode = 1u << z->maxbits;
    z->n_bits = Z_INIT_BITS;
    z->maxcode = (1u << Z_INIT_BITS) - 1;
    z->free_ent = z->block ? Z_FIRST : 256;
    z->oldcode = -1;
    return 0;
}

static int z_read(void *cookie, char *data, int length)
{
    struct zstream *z = cookie;
    if (z->failed || (!z->started && z_start_reading(z))) return -1;
    int produced = 0;
    while (produced < length) {
        if (z->stack_len) {
            data[produced++] = (char)z->stack[--z->stack_len];
            continue;
        }
        if (z->eof) break;
        int32_t code = z_getcode(z);
        if (code < 0) {
            if (z->failed) return produced ? produced : -1;
            z->eof = 1;
            break;
        }
        if (z->oldcode < 0) {
            z->oldcode = code;
            z->finchar = (uint8_t)code;
            if (code > 255) {
                z_fail(z, EINVAL);
                return produced ? produced : -1;
            }
            data[produced++] = (char)code;
            continue;
        }
        if (code == Z_CLEAR && z->block) {
            z->clear_flg = 1;
            z->free_ent = Z_FIRST - 1;
            code = z_getcode(z);
            if (code < 0) {
                if (z->failed) return produced ? produced : -1;
                z->eof = 1;
                break;
            }
        }
        int32_t incode = code;
        if ((uint32_t)code >= z->free_ent) {
            if ((uint32_t)code > z->free_ent) {
                z_fail(z, EINVAL);
                return produced ? produced : -1;
            }
            z->stack[z->stack_len++] = z->finchar;
            code = z->oldcode;
        }
        while (code >= 256) {
            if (z->stack_len >= (1 << Z_BITS)) {
                z_fail(z, EINVAL);
                return produced ? produced : -1;
            }
            z->stack[z->stack_len++] = z->suffix[code];
            code = z->prefix[code];
        }
        z->finchar = (uint8_t)code;
        z->stack[z->stack_len++] = z->finchar;
        if (z->free_ent < z->maxmaxcode) {
            z->prefix[z->free_ent] = (uint16_t)z->oldcode;
            z->suffix[z->free_ent] = z->finchar;
            ++z->free_ent;
        }
        z->oldcode = incode;
    }
    return produced;
}

static void z_free(struct zstream *z)
{
    free(z->keys);
    free(z->codes);
    free(z->prefix);
    free(z->suffix);
    free(z->stack);
    free(z);
}

static int z_close(void *cookie)
{
    struct zstream *z = cookie;
    int result = 0;
    if (z->writing && (z->failed || (z->started && ((z->ent >= 0 && z_output(z, z->ent)) || z_output(z, -1) ||
                                                     z_flush_io(z)))))
        result = -1;
    if (close(z->fd) != 0) {
        z_fail(z, errno);
        result = -1;
    }
    z_free(z);
    return result;
}

BRIDGE(b_zopen)
{
    const char *path = AS(c, 0), *mode = AS(c, 1);
    int bits = (int)A(c, 2);
    if (!path || !mode || (strcmp(mode, "r") && strcmp(mode, "w")) || bits < 0 || bits > Z_BITS) {
        guest_set_errno(EINVAL);
        R32(c, 0);
        return;
    }
    struct zstream *z = calloc(1, sizeof(*z));
    z->writing = mode[0] == 'w';
    z->ent = -1;
    if (z->writing) {
        z->maxbits = !bits ? Z_BITS : bits < Z_INIT_BITS ? Z_INIT_BITS : bits;
        z->block = 1;
        z->maxmaxcode = 1u << z->maxbits;
        z->n_bits = Z_INIT_BITS;
        z->maxcode = (1u << Z_INIT_BITS) - 1;
        z->free_ent = Z_FIRST;
        z->checkpoint = Z_CHECK_GAP;
        z->keys = calloc(Z_HASH, sizeof(*z->keys));
        z->codes = calloc(Z_HASH, sizeof(*z->codes));
        z->fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0666);
    } else {
        z->prefix = calloc(1 << Z_BITS, sizeof(*z->prefix));
        z->suffix = calloc(1 << Z_BITS, sizeof(*z->suffix));
        z->stack = malloc((1 << Z_BITS) + 2);
        z->fd = open(path, O_RDONLY);
    }
    if (z->fd < 0) {
        guest_set_errno(errno);
        z_free(z);
        R32(c, 0);
        return;
    }
    FILE *f = z->writing ? funopen(z, NULL, z_write, NULL, z_close) : funopen(z, z_read, NULL, NULL, z_close);
    if (!f) {
        guest_set_errno(errno);
        close(z->fd);
        z_free(z);
        R32(c, 0);
        return;
    }
    R32(c, bridge_guest_file(f));
}

static const struct bridge_def defs[] = {
    BDATA("___sF", 3 * GUEST_FILE_SIZE, init_sF),
    BDATA("___stdinp", 4, init_stdinp),
    BDATA("___stdoutp", 4, init_stdoutp),
    BDATA("___stderrp", 4, init_stderrp),
    BFN("_fopen", b_fopen),
    BFN("_fdopen", b_fdopen),
    BFN("_freopen", b_freopen),
    BFN("_tmpfile", b_tmpfile),
    BFN("_zopen", b_zopen),
    BFN("_popen", b_popen),
    BFN("_fclose", b_fclose),
    BFN("_pclose", b_pclose),
    BFN("_fread", b_fread),
    BFN("_fwrite", b_fwrite),
    BFN("_fgets", b_fgets),
    BFN("_fputs", b_fputs),
    BFN("_fputc", b_fputc),
    BFN("_putc", b_fputc),
    BFN("_putc_unlocked", b_fputc),
    BFN("_fgetc", b_fgetc),
    BFN("_getc", b_fgetc),
    BFN("_getc_unlocked", b_fgetc),
    BFN("_ungetc", b_ungetc),
    BFN("_putchar", b_putchar),
    BFN("_putchar_unlocked", b_putchar),
    BFN("_getchar", b_getchar),
    BFN("_puts", b_puts),
    BFN("_fflush", b_fflush),
    BFN("_fseek", b_fseek),
    BFN("_fseeko", b_fseeko),
    BFN("_ftell", b_ftell),
    BFN("_ftello", b_ftello),
    BFN("_rewind", b_rewind),
    BFN("_feof", b_feof),
    BFN("_ferror", b_ferror),
    BFN("_clearerr", b_clearerr),
    BFN("_fileno", b_fileno),
    BFN("_setvbuf", b_setvbuf),
    BFN("_setbuf", b_setbuf),
    BFN("_setlinebuf", b_setlinebuf),
    BFN("_fgetpos", b_fgetpos),
    BFN("_fsetpos", b_fsetpos),
    BFN("___sinit", b_sinit),
    BFN("___srget", b_srget),
    BFN("___swbuf", b_swbuf),
    BFN("_getline", b_getline),
    BFN("_getdelim", b_getdelim),
    BFN("_perror", b_perror),
    BFN("_remove", b_remove),
    BFN("_rename", b_rename),
    BFN("_mkstemp", b_mkstemp),
    BFN("_mkdtemp", b_mkdtemp),
    BFN("_printf", b_printf),
    BFN("_vprintf", b_vprintf),
    BFN("_fprintf", b_fprintf),
    BFN("_vfprintf", b_vfprintf),
    BFN("_dprintf", b_dprintf),
    BFN("_vdprintf", b_vdprintf),
    BFN("_sprintf", b_sprintf),
    BFN("_vsprintf", b_vsprintf),
    BFN("_snprintf", b_snprintf),
    BFN("_vsnprintf", b_vsnprintf),
    BFN("___sprintf_chk", b_sprintf_chk),
    BFN("___snprintf_chk", b_snprintf_chk),
    BFN("___vsprintf_chk", b_vsprintf_chk),
    BFN("___vsnprintf_chk", b_vsnprintf_chk),
    BFN("_asprintf", b_asprintf),
    BFN("_vasprintf", b_vasprintf),
    BFN("_sscanf", b_sscanf),
    BFN("_vsscanf", b_vsscanf),
    BFN("_fscanf", b_fscanf),
    BFN("_vfscanf", b_vfscanf),
    BFN("_scanf", b_scanf),
};

void bridge_stdio_register(void)
{
    s32_fork_lock(&files_lock, 0);
    bridge_register(defs, sizeof(defs) / sizeof(defs[0]));
}
