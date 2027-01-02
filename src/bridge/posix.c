#include "shown_folder.h"
#include "bridge.h"
#include "directories.h"
#include "format.h"
#include "handles.h"
#include "longtail.h"
#include "../fixes/fixes.h"
#include "../footprint.h"
#include "../log.h"
#include "../fork_locks.h"

#include <syslog.h>
#include <aio.h>
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <fnmatch.h>
#include <glob.h>
#include <limits.h>
#include <mach/mach.h>
#include <servers/bootstrap.h>
#include <math.h>
#include <netdb.h>
#include <netinet/in.h>
#include <pthread.h>
#include <sched.h>
#include <semaphore.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/shm.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>
#include <wchar.h>

enum {
    G_MAP_SHARED = 0x1,
    G_MAP_PRIVATE = 0x2,
    G_MAP_FIXED = 0x10,
    G_MAP_ANON = 0x1000,
    G_MAP_FAILED = 0xffffffffu,
};

enum { MAP_KIND_HOST = 1, MAP_KIND_COPY, MAP_KIND_SYSV };

struct gmapping {
    uint32_t start;
    uint32_t size;
    int kind;
    int fd;
    int writable;
    int64_t offset;
    uint64_t file_end; /* writes before it reach the file */
};

static struct gmapping *mappings;
static int mapping_count, mapping_room;
static pthread_mutex_t mappings_lock = PTHREAD_RECURSIVE_MUTEX_INITIALIZER;

static int fail(struct gcall *c, int result)
{
    if (result < 0) guest_set_errno(errno);
    R32(c, (uint32_t)result);
    return result;
}

static uint64_t round_up(uint64_t value, uint64_t align)
{
    return (value + align - 1) & ~(align - 1);
}

static uint64_t round_down(uint64_t value, uint64_t align)
{
    return value & ~(align - 1);
}

static int host_prot(int prot)
{
    int result = 0;
    if (prot & PROT_READ) result |= PROT_READ;
    if (prot & PROT_WRITE) result |= PROT_WRITE;
    if ((prot & PROT_EXEC) && gmem_identity()) result |= PROT_EXEC;
    return result;
}

static void host_blank(uint64_t start, uint64_t size)
{
    mmap(g2h((uint32_t)start), (size_t)size, PROT_NONE, MAP_ANON | MAP_PRIVATE | MAP_FIXED, S32_VM(S32_VM_GUEST), 0);
}

static void add_mapping(struct gmapping m)
{
    if (mapping_count == mapping_room) {
        mapping_room = mapping_room ? 2 * mapping_room : 64;
        mappings = realloc(mappings, (size_t)mapping_room * sizeof(*mappings));
        if (!mappings) s32_fatal("out of host memory for a file mapping");
    }
    mappings[mapping_count++] = m;
}

static int in_use(uint64_t start, uint64_t end)
{
    for (; start < end; start += GMEM_PAGE)
        if (gmem_page_prot((uint32_t)start) >= 0) return 1;
    return 0;
}

static void write_back(const struct gmapping *m, uint64_t start, uint64_t end)
{
    if (m->kind != MAP_KIND_COPY || !m->writable || m->fd < 0) return;
    uint64_t done = 0, total = end - start;
    while (done < total) {
        ssize_t n = pwrite(m->fd, g2h((uint32_t)(start + done)), (size_t)(total - done),
                           (off_t)(m->offset + (int64_t)(start - m->start + done)));
        if (n <= 0) break;
        done += (uint64_t)n;
    }
}

static void forget_range(uint64_t start, uint64_t end, uint64_t keep, uint64_t keep_end)
{
    if (keep_end <= start || keep >= end || keep >= keep_end) {
        if (end > start) gmem_forget((uint32_t)start, (uint32_t)(end - start));
        return;
    }
    if (keep > start) gmem_forget((uint32_t)start, (uint32_t)(keep - start));
    if (end > keep_end) gmem_forget((uint32_t)keep_end, (uint32_t)(end - keep_end));
}

/* with again set, the range is about to be mapped anew and stays taken until then */
static void release_range(uint32_t start, uint32_t size, int again)
{
    uint64_t end = (uint64_t)start + size;
    uint64_t hp = gmem_host_page();
    s32_lock(&mappings_lock);
    for (int k = 0; k < mapping_count;) {
        struct gmapping m = mappings[k];
        uint64_t ms = m.start, me = ms + m.size;
        uint64_t os = start > ms ? start : ms, oe = end < me ? end : me;
        if (os >= oe) {
            ++k;
            continue;
        }
        if (m.kind == MAP_KIND_SYSV) {
            os = ms;
            oe = me;
            shmdt(g2h(m.start));
            host_blank(ms, m.size);
            forget_range(ms, me, start, again ? end : start);
        } else if (m.kind == MAP_KIND_HOST) {
            /* a host page goes back once the program has let go of all of it */
            if (gmem_code_hook) gmem_code_hook((uint32_t)os, (uint32_t)(oe - os), 0);
            gmem_spare((uint32_t)os, (uint32_t)(oe - os));
            uint64_t first = round_down(os, hp), last = round_up(oe, hp);
            if (in_use(first, os)) first += hp;
            if (last > first && in_use(oe, last)) last -= hp;
            os = first;
            oe = last;
            if (os >= oe) {
                ++k;
                continue;
            }
            host_blank(os, oe - os);
            forget_range(os, oe, start, again ? end : start);
        } else {
            write_back(&m, os, oe);
            if (!again) gmem_unmap((uint32_t)os, (uint32_t)(oe - os));
        }
        mappings[k] = mappings[--mapping_count];
        int pieces = 0;
        if (ms < os) {
            struct gmapping piece = m;
            piece.size = (uint32_t)(os - ms);
            add_mapping(piece);
            ++pieces;
        }
        if (oe < me) {
            struct gmapping piece = m;
            piece.start = (uint32_t)oe;
            piece.size = (uint32_t)(me - oe);
            piece.offset = m.offset + (int64_t)(oe - ms);
            if (pieces && m.fd >= 0) piece.fd = dup(m.fd);
            add_mapping(piece);
            ++pieces;
        }
        if (!pieces && m.fd >= 0) close(m.fd);
    }
    uint64_t cursor = start;
    end = round_up(end, GMEM_PAGE);
    while (cursor < end && !again) {
        uint64_t gap_end = end, next = end;
        for (int k = 0; k < mapping_count; ++k) {
            uint64_t ms = mappings[k].start, me = ms + mappings[k].size;
            if (me <= cursor || ms >= gap_end) continue;
            if (ms <= cursor) {
                gap_end = cursor;
                if (me < next || next == end) next = me;
            } else {
                gap_end = ms;
            }
        }
        if (gap_end > cursor) {
            gmem_unmap((uint32_t)cursor, (uint32_t)(gap_end - cursor));
            cursor = gap_end;
        } else {
            cursor = next;
        }
    }
    s32_unlock(&mappings_lock);
}

/* Whether the unused rest of a host page there still belongs to a file, which writes would change. */
static int beside_a_file(uint64_t start, uint64_t end)
{
    int found = 0;
    s32_lock(&mappings_lock);
    for (int k = 0; k < mapping_count && !found; ++k) {
        const struct gmapping *m = &mappings[k];
        found = m->kind == MAP_KIND_HOST && m->start < end && (uint64_t)m->start + m->size > start && m->file_end > start;
    }
    s32_unlock(&mappings_lock);
    return found;
}

/* memory at a fixed place, which macOS gives only where nothing is unless the program says that it may be replaced */
static int is_for_programs(uint32_t address, uint64_t end)
{
    return end <= GMEM_PROGRAM_END || (address >= GMEM_TOP_PART && end <= GMEM_RUNTIME_END);
}

kern_return_t s32_claim(uint32_t address, uint32_t size, int prot, int replace)
{
    uint64_t end = round_up((uint64_t)address + size, GMEM_PAGE);
    if (!is_for_programs(address, end)) return KERN_INVALID_ADDRESS;
    size = (uint32_t)(end - address);
    if (replace) {
        release_range(address, size, 1);
        return gmem_map_failed(gmem_map(address, size, prot, 1), address, 1) ? KERN_INVALID_ADDRESS : KERN_SUCCESS;
    }
    int taken = gmem_claim(address, size, prot, !beside_a_file(address, end));
    return taken < 0 && address ? KERN_INVALID_ADDRESS : taken ? KERN_NO_SPACE : KERN_SUCCESS;
}

static int open_to_write(int fd) { return (fcntl(fd, F_GETFL) & O_ACCMODE) == O_RDWR; }

static uint32_t map_anonymous(uint32_t address, uint32_t length, int prot, int fixed, int *error)
{
    uint32_t result = gmem_map(address, length, prot & GPROT_RWX, fixed);
    if (!gmem_map_failed(result, address, fixed)) return result;
    *error = ENOMEM;
    return G_MAP_FAILED;
}

static uint32_t guest_mmap(uint32_t address, uint32_t length, int prot, int flags, int fd, int64_t offset, int *error)
{
    if (!length) {
        *error = EINVAL;
        return G_MAP_FAILED;
    }
    int fixed = (flags & G_MAP_FIXED) != 0;
    if (fixed && (address & (GMEM_PAGE - 1))) {
        *error = EINVAL;
        return G_MAP_FAILED;
    }
    if (!is_for_programs(address, round_up((uint64_t)address + length, GMEM_PAGE))) {
        if (fixed) {
            *error = ENOMEM;
            return G_MAP_FAILED;
        }
        address = 0;
    }
    struct stat st;
    if (!(flags & G_MAP_ANON)) {
        if (offset & (GMEM_PAGE - 1)) {
            *error = EINVAL;
            return G_MAP_FAILED;
        }
        if (fstat(fd, &st) != 0) {
            *error = EBADF;
            return G_MAP_FAILED;
        }
    }
    if (fixed) release_range(address, (uint32_t)round_up(length, GMEM_PAGE), 1);
    int shared = (flags & G_MAP_SHARED) != 0, anonymous = (flags & G_MAP_ANON) != 0;
    if (anonymous && !shared) return map_anonymous(address, length, prot, fixed, error);
    if (anonymous) {
        fd = -1; /* it may be a tag */
        offset = 0;
    }
    if (shared && gmem_share_hook) gmem_share_hook();
    uint64_t hp = gmem_host_page(), span = round_up(length, hp);
    uint32_t used = (uint32_t)round_up(length, GMEM_PAGE);
    /* the rest of the last host page may belong to something else */
    int whole = !fixed || (address && !(address % hp) && (span == used || gmem_is_free(address + used, (uint32_t)span - used)));
    if (!(offset % (int64_t)hp) && whole) {
        uint32_t result = gmem_reserve(address, length, (uint32_t)hp, prot & GPROT_RWX, fixed);
        if (result) {
            void *target = g2h(result);
            int want = gmem_identity() ? host_prot(prot) : anonymous ? PROT_READ | PROT_WRITE : host_prot(prot) | PROT_READ;
            int kind = MAP_FIXED | (shared ? MAP_SHARED : MAP_PRIVATE) | (anonymous ? MAP_ANON : 0);
            void *mapped = mmap(target, (size_t)span, want, kind, fd, (off_t)offset);
            if (mapped == MAP_FAILED && errno == EPERM && (want & PROT_EXEC)) {
                /* macOS maps an unsigned file as code only in two steps */
                mapped = mmap(target, (size_t)span, want & ~PROT_EXEC, kind, fd, (off_t)offset);
                if (mapped == target && mprotect(target, (size_t)span, want)) mapped = MAP_FAILED;
            }
            if (mapped == target) {
                gmem_note(result, (uint32_t)span, GKIND_FILE);
                s32_lock(&mappings_lock);
                uint64_t file_end = 0;
                if (shared && !anonymous) file_end = open_to_write(fd) ? result + round_up(st.st_size > offset ? (uint64_t)(st.st_size - offset) : 0, GMEM_PAGE) : UINT64_MAX;
                add_mapping((struct gmapping){result, (uint32_t)span, MAP_KIND_HOST, -1, 0, offset, file_end});
                if (span > used) gmem_spare(result + used, (uint32_t)span - used);
                s32_unlock(&mappings_lock);
                if (gmem_enforced && (anonymous || !(prot & PROT_READ))) gmem_protect(result, used, prot & GPROT_RWX);
                return result;
            }
            *error = errno;
            host_blank(result, span);
            gmem_forget(result, (uint32_t)span);
            if (*error != EINVAL) return G_MAP_FAILED;
        } else if (fixed) {
            *error = ENOMEM;
            return G_MAP_FAILED;
        }
    }
    if (anonymous) return map_anonymous(address, length, prot, fixed, error);
    uint32_t result = gmem_map(address, length, GPROT_RW, fixed);
    if (gmem_map_failed(result, address, fixed)) {
        *error = ENOMEM;
        return G_MAP_FAILED;
    }
    uint32_t done = 0;
    while (done < length) {
        ssize_t n = pread(fd, g2h(result + done), length - done, (off_t)(offset + done));
        if (n <= 0) break;
        done += (uint32_t)n;
    }
    gmem_protect(result, length, prot & GPROT_RWX);
    if (shared) {
        s32_lock(&mappings_lock);
        add_mapping((struct gmapping){result, (uint32_t)round_up(length, GMEM_PAGE), MAP_KIND_COPY, dup(fd),
                                      (prot & PROT_WRITE) != 0, offset, 0});
        s32_unlock(&mappings_lock);
    }
    return result;
}

static void map_file(struct gcall *c, uint32_t within)
{
    int error = 0;
    uint32_t address = A(c, 0), length = A(c, 1);
    if (length) length += within;
    if (A(c, 3) & G_MAP_FIXED) address -= within;
    uint32_t result = guest_mmap(address, length, (int)A(c, 2), (int)A(c, 3), (int)A(c, 4), AQ(c, 5) - within, &error);
    if (result == G_MAP_FAILED) guest_set_errno(error);
    else result += within;
    R32(c, result);
}

BRIDGE(b_mmap) { map_file(c, A(c, 3) & G_MAP_ANON ? 0 : A(c, 5) & (GMEM_PAGE - 1)); }

BRIDGE(b_mmap_unix2003)
{
    if (!(A(c, 5) & (GMEM_PAGE - 1)) && A(c, 3) & (G_MAP_SHARED | G_MAP_PRIVATE)) {
        map_file(c, 0);
        return;
    }
    guest_set_errno(EINVAL);
    R32(c, G_MAP_FAILED);
}

BRIDGE(b_map_fd)
{
    int fd = (int)A(c, 0);
    uint32_t offset = A(c, 1), va = A(c, 2), size = A(c, 4);
    int findspace = A(c, 3) != 0;
    struct stat st;
    int mode = fcntl(fd, F_GETFL);
    if (mode < 0 || fstat(fd, &st) != 0) {
        R32(c, (uint32_t)errno);
        return;
    }
    if (!S_ISREG(st.st_mode)) {
        R32(c, KERN_INVALID_ARGUMENT);
        return;
    }
    if ((mode & O_ACCMODE) == O_WRONLY) {
        R32(c, KERN_PROTECTION_FAILURE);
        return;
    }
    if (offset & (GMEM_PAGE - 1)) {
        R32(c, KERN_INVALID_ARGUMENT);
        return;
    }
    if (!size) {
        R32(c, KERN_SUCCESS);
        return;
    }
    uint32_t span = (uint32_t)round_up(size, GMEM_PAGE), target = 0;
    if (!findspace) {
        target = gr32(va);
        if (target & (GMEM_PAGE - 1)) {
            R32(c, KERN_INVALID_ADDRESS);
            return;
        }
    }
    int error = 0;
    uint32_t result = guest_mmap(target, span, PROT_READ | PROT_WRITE,
                                 G_MAP_ANON | G_MAP_PRIVATE | (findspace ? 0 : G_MAP_FIXED), -1, 0, &error);
    if (result == G_MAP_FAILED) {
        R32(c, KERN_NO_SPACE);
        return;
    }
    uint32_t done = 0;
    while (done < span) {
        ssize_t n = pread(fd, g2h(result + done), span - done, (off_t)offset + done);
        if (n <= 0) break;
        done += (uint32_t)n;
    }
    if (findspace) gw32(va, result);
    R32(c, KERN_SUCCESS);
}

static void release_known(uint64_t start, uint64_t end)
{
    start = round_down(start, GMEM_PAGE);
    end = round_up(end, GMEM_PAGE);
    uint64_t top = start > GMEM_TOP_PART ? start : GMEM_TOP_PART, top_end = end < GMEM_RUNTIME_END ? end : GMEM_RUNTIME_END;
    if (end > GMEM_PROGRAM_END) end = GMEM_PROGRAM_END;
    if (start < end) release_range((uint32_t)start, (uint32_t)(end - start), 0);
    if (top < top_end) release_range((uint32_t)top, (uint32_t)(top_end - top), 0);
}

BRIDGE(b_munmap)
{
    uint32_t address = A(c, 0), length = A(c, 1);
    if ((address & (GMEM_PAGE - 1)) || !length || (uint64_t)address + length > UINT64_C(0x100000000)) {
        guest_set_errno(EINVAL);
        R32(c, (uint32_t)-1);
        return;
    }
    release_known(address, (uint64_t)address + length);
    R32(c, 0);
}

/* a file mapped only to read may be written to from now on, unless it was opened only to read and is shared */
static int open_files(uint32_t address, uint32_t size, int prot)
{
    int failed = 0;
    if (gmem_identity() || !(prot & GPROT_W)) return 0;
    uint64_t end = (uint64_t)address + size, hp = gmem_host_page();
    s32_lock(&mappings_lock);
    for (int k = 0; k < mapping_count && !failed; ++k) {
        const struct gmapping *m = &mappings[k];
        uint64_t os = address > m->start ? address : m->start, oe = end < (uint64_t)m->start + m->size ? end : (uint64_t)m->start + m->size;
        if (m->kind != MAP_KIND_HOST || os >= oe) continue;
        os = round_down(os, hp);
        failed = mprotect(g2h((uint32_t)os), (size_t)(round_up(oe, hp) - os), PROT_READ | PROT_WRITE);
    }
    s32_unlock(&mappings_lock);
    return failed;
}

BRIDGE(b_mprotect)
{
    uint32_t address = A(c, 0);
    if (address & (GMEM_PAGE - 1)) {
        guest_set_errno(EINVAL);
        R32(c, (uint32_t)-1);
        return;
    }
    int prot = (int)A(c, 2) & GPROT_RWX, result = open_files(address, A(c, 1), prot);
    if (!result) result = gmem_protect(address, A(c, 1), prot);
    if (!result && prot & GPROT_X) fixes_executable(address, A(c, 1));
    fail(c, result);
}

BRIDGE(b_msync)
{
    uint64_t start = A(c, 0), end = start + A(c, 1);
    uint64_t hp = gmem_host_page();
    s32_lock(&mappings_lock);
    for (int k = 0; k < mapping_count; ++k) {
        struct gmapping *m = &mappings[k];
        uint64_t os = start > m->start ? start : m->start;
        uint64_t oe = end < (uint64_t)m->start + m->size ? end : (uint64_t)m->start + m->size;
        if (os >= oe) continue;
        if (m->kind == MAP_KIND_HOST) {
            uint64_t s = round_down(os, hp), e = round_up(oe, hp);
            msync(g2h((uint32_t)s), (size_t)(e - s), (int)A(c, 2));
        } else {
            write_back(m, os, oe);
        }
    }
    s32_unlock(&mappings_lock);
    R32(c, 0);
}

BRIDGE(b_madvise) { R32(c, 0); }

BRIDGE(b_shm_open) { fail(c, shm_open(AS(c, 0), (int)A(c, 1), (mode_t)A(c, 2))); }
BRIDGE(b_shm_unlink) { fail(c, shm_unlink(AS(c, 0))); }

BRIDGE(b_shmget) { fail(c, shmget((key_t)A(c, 0), A(c, 1), (int)A(c, 2))); }

BRIDGE(b_shmat)
{
    int id = (int)A(c, 0), flags = (int)A(c, 2);
    uint32_t address = A(c, 1);
    struct shmid_ds ds;
    if (shmctl(id, IPC_STAT, &ds) != 0) {
        guest_set_errno(errno);
        R32(c, G_MAP_FAILED);
        return;
    }
    uint64_t hp = gmem_host_page();
    if (address && (flags & SHM_RND)) address = (uint32_t)round_down(address, hp);
    if (address % hp) {
        guest_set_errno(EINVAL);
        R32(c, G_MAP_FAILED);
        return;
    }
    int prot = (flags & SHM_RDONLY) ? GPROT_R : GPROT_RW;
    uint64_t span = round_up(ds.shm_segsz, hp);
    uint32_t result = gmem_reserve(address, (uint32_t)span, (uint32_t)hp, prot, address != 0);
    if (!result) {
        guest_set_errno(ENOMEM);
        R32(c, G_MAP_FAILED);
        return;
    }
    munmap(g2h(result), (size_t)span);
    if (gmem_share_hook) gmem_share_hook();
    void *attached = shmat(id, g2h(result), flags & SHM_RDONLY);
    if (attached != g2h(result)) {
        int e = attached == (void *)-1 ? errno : EINVAL;
        if (attached != (void *)-1) shmdt(attached);
        host_blank(result, span);
        gmem_forget(result, (uint32_t)span);
        guest_set_errno(e);
        R32(c, G_MAP_FAILED);
        return;
    }
    s32_lock(&mappings_lock);
    add_mapping((struct gmapping){result, (uint32_t)span, MAP_KIND_SYSV, -1, 0, 0, 0});
    s32_unlock(&mappings_lock);
    R32(c, result);
}

BRIDGE(b_shmdt)
{
    uint32_t address = A(c, 0);
    s32_lock(&mappings_lock);
    for (int k = 0; k < mapping_count; ++k) {
        if (mappings[k].kind == MAP_KIND_SYSV && mappings[k].start == address) {
            uint32_t size = mappings[k].size;
            s32_unlock(&mappings_lock);
            release_range(address, size, 0);
            R32(c, 0);
            return;
        }
    }
    s32_unlock(&mappings_lock);
    guest_set_errno(EINVAL);
    R32(c, (uint32_t)-1);
}

static void shmctl_common(struct gcall *c, int modern)
{
    int id = (int)A(c, 0), cmd = (int)A(c, 1);
    uint32_t buf = A(c, 2);
    struct shmid_ds ds;
    memset(&ds, 0, sizeof(ds));
    if (cmd == IPC_RMID) {
        fail(c, shmctl(id, IPC_RMID, NULL));
        return;
    }
    if (cmd != IPC_STAT && cmd != IPC_SET) {
        guest_set_errno(EINVAL);
        R32(c, (uint32_t)-1);
        return;
    }
    if (!buf) {
        guest_set_errno(EFAULT);
        R32(c, (uint32_t)-1);
        return;
    }
    if (shmctl(id, IPC_STAT, &ds) != 0) {
        fail(c, -1);
        return;
    }
    if (cmd == IPC_SET) {
        if (modern) {
            ds.shm_perm.uid = gr32(buf);
            ds.shm_perm.gid = gr32(buf + 4);
            ds.shm_perm.mode = gr16(buf + 16);
        } else {
            ds.shm_perm.uid = gr16(buf + 4);
            ds.shm_perm.gid = gr16(buf + 6);
            ds.shm_perm.mode = gr16(buf + 8);
        }
        fail(c, shmctl(id, IPC_SET, &ds));
        return;
    }
    if (modern) {
        memset(g2h(buf), 0, 56);
        gw32(buf, ds.shm_perm.uid);
        gw32(buf + 4, ds.shm_perm.gid);
        gw32(buf + 8, ds.shm_perm.cuid);
        gw32(buf + 12, ds.shm_perm.cgid);
        gw16(buf + 16, ds.shm_perm.mode);
        gw16(buf + 18, ds.shm_perm._seq);
        gw32(buf + 20, (uint32_t)ds.shm_perm._key);
        gw32(buf + 24, (uint32_t)ds.shm_segsz);
        gw32(buf + 28, (uint32_t)ds.shm_lpid);
        gw32(buf + 32, (uint32_t)ds.shm_cpid);
        gw16(buf + 36, ds.shm_nattch);
        gw32(buf + 40, (uint32_t)ds.shm_atime);
        gw32(buf + 44, (uint32_t)ds.shm_dtime);
        gw32(buf + 48, (uint32_t)ds.shm_ctime);
    } else {
        memset(g2h(buf), 0, 48);
        gw16(buf, (uint16_t)ds.shm_perm.cuid);
        gw16(buf + 2, (uint16_t)ds.shm_perm.cgid);
        gw16(buf + 4, (uint16_t)ds.shm_perm.uid);
        gw16(buf + 6, (uint16_t)ds.shm_perm.gid);
        gw16(buf + 8, ds.shm_perm.mode);
        gw16(buf + 10, ds.shm_perm._seq);
        gw32(buf + 12, (uint32_t)ds.shm_perm._key);
        gw32(buf + 16, (uint32_t)ds.shm_segsz);
        gw32(buf + 20, (uint32_t)ds.shm_lpid);
        gw32(buf + 24, (uint32_t)ds.shm_cpid);
        gw16(buf + 28, ds.shm_nattch);
        gw32(buf + 32, (uint32_t)ds.shm_atime);
        gw32(buf + 36, (uint32_t)ds.shm_dtime);
        gw32(buf + 40, (uint32_t)ds.shm_ctime);
    }
    R32(c, 0);
}

BRIDGE(b_shmctl) { shmctl_common(c, 0); }
BRIDGE(b_shmctl_unix2003) { shmctl_common(c, 1); }

static uint32_t guest_sem(sem_t *host)
{
    return host == SEM_FAILED ? 0xffffffffu : handle_for_opaque(host);
}

static sem_t *host_sem(uint32_t guest)
{
    return guest == 0xffffffffu ? NULL : handle_host(guest);
}

BRIDGE(b_sem_open)
{
    sem_t *s = sem_open(AS(c, 0), (int)A(c, 1), (mode_t)A(c, 2), A(c, 3));
    if (s == SEM_FAILED) guest_set_errno(errno);
    R32(c, guest_sem(s));
}

BRIDGE(b_sem_close)
{
    sem_t *s = host_sem(A(c, 0));
    if (!s) {
        guest_set_errno(EINVAL);
        R32(c, (uint32_t)-1);
        return;
    }
    handle_detach(A(c, 0));
    int r = sem_close(s);
    if (!r) handle_drop(A(c, 0));
    fail(c, r);
}

BRIDGE(b_sem_unlink) { fail(c, sem_unlink(AS(c, 0))); }

BRIDGE(b_sem_post)
{
    sem_t *s = host_sem(A(c, 0));
    fail(c, s ? sem_post(s) : (errno = EINVAL, -1));
}

BRIDGE(b_sem_wait)
{
    sem_t *s = host_sem(A(c, 0));
    if (!s) {
        guest_set_errno(EINVAL);
        R32(c, (uint32_t)-1);
        return;
    }
    int point = bridge_cancel_point_begin();
    int r = sem_wait(s);
    int e = errno;
    bridge_cancel_point_end(point);
    errno = e;
    fail(c, r);
}

BRIDGE(b_sem_trywait)
{
    sem_t *s = host_sem(A(c, 0));
    fail(c, s ? sem_trywait(s) : (errno = EINVAL, -1));
}

BRIDGE(b_sem_getvalue)
{
    guest_set_errno(ENOSYS);
    R32(c, (uint32_t)-1);
}

BRIDGE(b_sem_unnamed)
{
    guest_set_errno(ENOSYS);
    R32(c, (uint32_t)-1);
}

BRIDGE(b_fnmatch) { R32(c, (uint32_t)fnmatch(AS(c, 0), AS(c, 1), (int)A(c, 2))); }

enum { G_GLOB_APPEND = 0x1, G_GLOB_DOOFFS = 0x2, G_GLOB_ALTDIRFUNC = 0x40, G_GLOB_NOSPACE = -1 };

static int by_directory(const void *a, const void *b)
{
    return s32_path_order(*(const char *const *)a, *(const char *const *)b);
}

static _Thread_local uint32_t glob_complaint, glob_block;

static int glob_failed(const char *path, int error)
{
    uint32_t copy = gstrdup(path), args[] = {glob_block, copy, (uint32_t)error};
    int stop = (int)(uint32_t)(glob_block ? cpu_call(gr32(glob_block + 12), args, 3) : cpu_call(glob_complaint, args + 1, 2));
    gfree(copy);
    return stop;
}

static void find_files(struct gcall *c, int block)
{
    uint32_t g = A(c, 3);
    int flags = (int)A(c, 1);
    if (!g || (flags & G_GLOB_ALTDIRFUNC)) {
        R32(c, (uint32_t)GLOB_NOSPACE);
        return;
    }
    glob_t host;
    memset(&host, 0, sizeof(host));
    uint32_t old_complaint = glob_complaint, old_block = glob_block;
    glob_complaint = A(c, 2);
    glob_block = block ? A(c, 2) : 0;
    int r = glob(AS(c, 0), flags & ~(G_GLOB_APPEND | G_GLOB_DOOFFS | G_GLOB_ALTDIRFUNC), A(c, 2) ? glob_failed : NULL, &host);
    glob_complaint = old_complaint;
    glob_block = old_block;
    uint32_t offs = (flags & G_GLOB_DOOFFS) ? gr32(g + 8) : 0;
    uint32_t old_count = (flags & G_GLOB_APPEND) ? gr32(g) : 0;
    uint32_t old_vector = (flags & G_GLOB_APPEND) ? gr32(g + 16) : 0;
    uint32_t added = r == 0 || r == GLOB_ABORTED ? (uint32_t)host.gl_pathc : 0;
    if (added && (flags & GLOB_NOSORT)) qsort(host.gl_pathv, added, sizeof(*host.gl_pathv), by_directory);
    if (r != 0 && r != GLOB_NOMATCH && r != GLOB_ABORTED) {
        globfree(&host);
        R32(c, (uint32_t)r);
        return;
    }
    uint32_t total = old_count + added;
    uint32_t vector = gcalloc(offs + total + 1, 4);
    for (uint32_t k = 0; k < old_count; ++k) gw32(vector + 4 * (offs + k), gr32(old_vector + 4 * (offs + k)));
    for (uint32_t k = 0; k < added; ++k) gw32(vector + 4 * (offs + old_count + k), gstrdup(host.gl_pathv[k]));
    if (old_vector) gfree(old_vector);
    gw32(g, total);
    gw32(g + 4, (uint32_t)((flags & G_GLOB_APPEND ? gr32(g + 4) : 0) + (uint32_t)host.gl_matchc));
    if (!(flags & G_GLOB_DOOFFS)) gw32(g + 8, 0);
    gw32(g + 12, (uint32_t)(flags | (host.gl_flags & GLOB_MAGCHAR)));
    gw32(g + 16, vector);
    globfree(&host);
    R32(c, (uint32_t)r);
}

BRIDGE(b_glob) { find_files(c, 0); }
BRIDGE(b_glob_b) { find_files(c, 1); }

BRIDGE(b_globfree)
{
    uint32_t g = A(c, 0);
    if (!g) return;
    uint32_t vector = gr32(g + 16), offs = gr32(g + 8), count = gr32(g);
    if (vector) {
        for (uint32_t k = 0; k < count; ++k) {
            uint32_t path = gr32(vector + 4 * (offs + k));
            if (path) gfree(path);
        }
        gfree(vector);
    }
    gw32(g, 0);
    gw32(g + 16, 0);
}

struct aio_record {
    uint32_t cb;
    int error;
    int32_t result;
    int used;
};
static struct aio_record aio_records[64];
static pthread_mutex_t aio_lock = PTHREAD_MUTEX_INITIALIZER;

enum { G_SIGEV_SIGNAL = 1, G_LIO_READ = 1, G_LIO_WRITE = 2, G_LIO_NOWAIT = 1, G_LIO_WAIT = 2 };

void bridge_forward(const char *name, uint32_t *id, struct gcall *c);

static void aio_signal(struct gcall *c, uint32_t event)
{
    static uint32_t id;
    if (!event || gr32(event) != G_SIGEV_SIGNAL) return;
    uint32_t args[] = {(uint32_t)getpid(), gr32(event + 4)};
    struct gcall inner = *c;
    inner.args = args;
    bridge_forward("_kill", &id, &inner);
}

static int aio_done(uint32_t cb, int error, int32_t result)
{
    pthread_mutex_lock(&aio_lock);
    struct aio_record *slot = NULL;
    for (int k = 0; k < 64; ++k) {
        if (aio_records[k].used && aio_records[k].cb == cb) slot = &aio_records[k];
    }
    for (int k = 0; !slot && k < 64; ++k) {
        if (!aio_records[k].used) slot = &aio_records[k];
    }
    if (slot) *slot = (struct aio_record){cb, error, result, 1};
    pthread_mutex_unlock(&aio_lock);
    return slot ? 0 : -1;
}

static int aio_transfer(uint32_t cb, int write_op)
{
    int fd = (int)gr32(cb);
    int64_t offset = (int64_t)gr64(cb + 4);
    uint32_t buffer = gr32(cb + 12), count = gr32(cb + 16);
    ssize_t n = write_op ? pwrite(fd, g2h(buffer), count, (off_t)offset) : pread(fd, g2h(buffer), count, (off_t)offset);
    return aio_done(cb, n < 0 ? errno : 0, (int32_t)n);
}

static void aio_one(struct gcall *c, int write_op)
{
    int r = aio_transfer(A(c, 0), write_op);
    if (r) guest_set_errno(EAGAIN);
    else aio_signal(c, A(c, 0) + 24);
    R32(c, (uint32_t)r);
}

BRIDGE(b_aio_read) { aio_one(c, 0); }
BRIDGE(b_aio_write) { aio_one(c, 1); }

BRIDGE(b_aio_fsync)
{
    if (A(c, 0) != O_SYNC && A(c, 0) != O_DSYNC) {
        guest_set_errno(EINVAL);
        R32(c, (uint32_t)-1);
        return;
    }
    int r = fsync((int)gr32(A(c, 1)));
    r = aio_done(A(c, 1), r ? errno : 0, r);
    if (r) guest_set_errno(EAGAIN);
    else aio_signal(c, A(c, 1) + 24);
    R32(c, (uint32_t)r);
}

BRIDGE(b_lio_listio)
{
    uint32_t mode = A(c, 0), list = A(c, 1), count = A(c, 2);
    if ((mode != G_LIO_NOWAIT && mode != G_LIO_WAIT) || count > 16) {
        guest_set_errno(EINVAL);
        R32(c, (uint32_t)-1);
        return;
    }
    int result = 0;
    for (uint32_t k = 0; k < count; ++k) {
        uint32_t cb = gr32(list + 4 * k), operation = cb ? gr32(cb + 44) : 0;
        if (operation != G_LIO_READ && operation != G_LIO_WRITE) continue;
        if (aio_transfer(cb, operation == G_LIO_WRITE)) result = EAGAIN;
        else aio_signal(c, cb + 24);
    }
    if (mode == G_LIO_NOWAIT) aio_signal(c, A(c, 3));
    if (result) guest_set_errno(result);
    R32(c, result ? (uint32_t)-1 : 0);
}

static struct aio_record *aio_find(uint32_t cb)
{
    for (int k = 0; k < 64; ++k) {
        if (aio_records[k].used && aio_records[k].cb == cb) return &aio_records[k];
    }
    return NULL;
}

BRIDGE(b_aio_error)
{
    pthread_mutex_lock(&aio_lock);
    struct aio_record *r = aio_find(A(c, 0));
    int error = r ? r->error : -1;
    pthread_mutex_unlock(&aio_lock);
    if (error < 0) guest_set_errno(EINVAL);
    R32(c, (uint32_t)error);
}

BRIDGE(b_aio_return)
{
    pthread_mutex_lock(&aio_lock);
    struct aio_record *r = aio_find(A(c, 0));
    int32_t result = -1;
    int error = EINVAL;
    if (r) {
        result = r->result;
        error = r->error;
        r->used = 0;
    }
    pthread_mutex_unlock(&aio_lock);
    if (result < 0) guest_set_errno(error);
    R32(c, (uint32_t)result);
}

BRIDGE(b_aio_suspend) { R32(c, 0); }
BRIDGE(b_aio_cancel) { R32(c, AIO_ALLDONE); }

int s32_network_disabled(void)
{
    static int cached = -1;
    if (cached < 0) cached = getenv("S32_NO_NETWORK") != NULL;
    return cached;
}

static int address_kind(const struct sockaddr *a, socklen_t n)
{
    if (!a) return 1;
    if (a->sa_family == AF_INET && n >= sizeof(struct sockaddr_in)) {
        uint32_t ip = ntohl(((const struct sockaddr_in *)a)->sin_addr.s_addr);
        return ip >> 24 == 127 ? 1 : ip == INADDR_ANY ? 2 : 0;
    }
    if (a->sa_family == AF_INET6 && n >= sizeof(struct sockaddr_in6)) {
        const struct in6_addr *ip = &((const struct sockaddr_in6 *)a)->sin6_addr;
        if (IN6_IS_ADDR_LOOPBACK(ip)) return 1;
        if (IN6_IS_ADDR_UNSPECIFIED(ip)) return 2;
        if (IN6_IS_ADDR_V4MAPPED(ip)) return ip->s6_addr[12] == 127 ? 1 : 0;
        return 0;
    }
    return a->sa_family == AF_INET || a->sa_family == AF_INET6 ? 0 : 1;
}

int s32_sockaddr_is_loopback(const struct sockaddr *address, socklen_t length)
{
    return address_kind(address, length) == 1;
}

static int refuse(struct gcall *c)
{
    guest_set_errno(EACCES);
    R32(c, (uint32_t)-1);
    return 1;
}

BRIDGE(b_socket) { fail(c, socket((int)A(c, 0), (int)A(c, 1), (int)A(c, 2))); }
BRIDGE(b_connect)
{
    if (s32_network_disabled() && address_kind(AP(c, 1), (socklen_t)A(c, 2)) != 1 && refuse(c)) return;
    fail(c, connect((int)A(c, 0), AP(c, 1), (socklen_t)A(c, 2)));
}
BRIDGE(b_bind)
{
    const struct sockaddr *a = AP(c, 1);
    socklen_t n = (socklen_t)A(c, 2);
    int kind = s32_network_disabled() ? address_kind(a, n) : 1;
    if (!kind && refuse(c)) return;
    if (kind == 2) {
        struct sockaddr_storage copy;
        memcpy(&copy, a, n < sizeof(copy) ? n : sizeof(copy));
        if (a->sa_family == AF_INET) ((struct sockaddr_in *)&copy)->sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        else ((struct sockaddr_in6 *)&copy)->sin6_addr = in6addr_loopback;
        fail(c, bind((int)A(c, 0), (const struct sockaddr *)&copy, n));
        return;
    }
    fail(c, bind((int)A(c, 0), a, n));
}
BRIDGE(b_listen) { fail(c, listen((int)A(c, 0), (int)A(c, 1))); }
BRIDGE(b_accept)
{
    socklen_t length = A(c, 2) ? gr32(A(c, 2)) : 0;
    int r = accept((int)A(c, 0), AP(c, 1), A(c, 2) ? &length : NULL);
    if (r >= 0 && A(c, 2)) gw32(A(c, 2), length);
    fail(c, r);
}
BRIDGE(b_shutdown) { fail(c, shutdown((int)A(c, 0), (int)A(c, 1))); }
BRIDGE(b_send)
{
    int point = bridge_cancel_point_begin();
    ssize_t r = send((int)A(c, 0), AP(c, 1), A(c, 2), (int)A(c, 3));
    bridge_cancel_point_end(point);
    fail(c, (int)r);
}
BRIDGE(b_recv)
{
    int point = bridge_cancel_point_begin();
    ssize_t r = recv((int)A(c, 0), AP(c, 1), A(c, 2), (int)A(c, 3));
    bridge_cancel_point_end(point);
    fail(c, (int)r);
}
BRIDGE(b_sendto)
{
    if (s32_network_disabled() && A(c, 4) && address_kind(AP(c, 4), (socklen_t)A(c, 5)) != 1 && refuse(c)) return;
    fail(c, (int)sendto((int)A(c, 0), AP(c, 1), A(c, 2), (int)A(c, 3), AP(c, 4), (socklen_t)A(c, 5)));
}
BRIDGE(b_recvfrom)
{
    socklen_t length = A(c, 5) ? gr32(A(c, 5)) : 0;
    ssize_t r = recvfrom((int)A(c, 0), AP(c, 1), A(c, 2), (int)A(c, 3), AP(c, 4), A(c, 5) ? &length : NULL);
    if (r >= 0 && A(c, 5)) gw32(A(c, 5), length);
    fail(c, (int)r);
}
/* the timeouts are the only options whose structure is larger on the host */
static int timeout_option(struct gcall *c)
{
    return (int)A(c, 1) == SOL_SOCKET && ((int)A(c, 2) == SO_RCVTIMEO || (int)A(c, 2) == SO_SNDTIMEO);
}
BRIDGE(b_setsockopt)
{
    if (timeout_option(c) && A(c, 3) && A(c, 4) >= 8) {
        struct timeval tv = {(int32_t)gr32(A(c, 3)), (int32_t)gr32(A(c, 3) + 4)};
        fail(c, setsockopt((int)A(c, 0), SOL_SOCKET, (int)A(c, 2), &tv, sizeof(tv)));
        return;
    }
    fail(c, setsockopt((int)A(c, 0), (int)A(c, 1), (int)A(c, 2), AP(c, 3), (socklen_t)A(c, 4)));
}
BRIDGE(b_getsockopt)
{
    socklen_t length = A(c, 4) ? gr32(A(c, 4)) : 0;
    int r;
    if (timeout_option(c) && A(c, 3) && A(c, 4)) {
        struct timeval tv = {0, 0};
        socklen_t size = sizeof(tv);
        r = getsockopt((int)A(c, 0), SOL_SOCKET, (int)A(c, 2), &tv, &size);
        int32_t narrow[2] = {(int32_t)tv.tv_sec, tv.tv_usec};
        if (length > sizeof(narrow)) length = sizeof(narrow);
        if (!r) memcpy(AP(c, 3), narrow, length);
    } else {
        r = getsockopt((int)A(c, 0), (int)A(c, 1), (int)A(c, 2), AP(c, 3), &length);
    }
    if (!r && A(c, 4)) gw32(A(c, 4), length);
    fail(c, r);
}
BRIDGE(b_getsockname)
{
    socklen_t length = A(c, 2) ? gr32(A(c, 2)) : 0;
    int r = getsockname((int)A(c, 0), AP(c, 1), &length);
    if (!r && A(c, 2)) gw32(A(c, 2), length);
    fail(c, r);
}
BRIDGE(b_getpeername)
{
    socklen_t length = A(c, 2) ? gr32(A(c, 2)) : 0;
    int r = getpeername((int)A(c, 0), AP(c, 1), &length);
    if (!r && A(c, 2)) gw32(A(c, 2), length);
    fail(c, r);
}
BRIDGE(b_inet_addr) { R32(c, inet_addr(AS(c, 0))); }
BRIDGE(b_inet_ntoa)
{
    static __thread uint32_t buffer;
    if (!buffer) buffer = gcalloc(1, 16);
    struct in_addr in = {A(c, 0)};
    strlcpy(g2h(buffer), inet_ntoa(in), 16);
    R32(c, buffer);
}
BRIDGE(b_htonl) { R32(c, htonl(A(c, 0))); }
BRIDGE(b_htons) { R32(c, htons((uint16_t)A(c, 0))); }

static uint32_t guest_hostent(const struct hostent *h)
{
    static __thread uint32_t previous;
    if (previous) gfree(previous);
    previous = 0;
    if (!h) return 0;
    uint32_t aliases = 0, addresses = 0;
    size_t name = strlen(h->h_name) + 1, strings = 0;
    while (h->h_aliases && h->h_aliases[aliases]) strings += strlen(h->h_aliases[aliases++]) + 1;
    while (h->h_addr_list && h->h_addr_list[addresses]) ++addresses;
    uint32_t size = (uint32_t)(20 + 4 * (aliases + 1) + 4 * (addresses + 1) + (size_t)h->h_length * addresses + name +
                               strings);
    uint32_t block = gcalloc(1, size);
    uint32_t alias_vector = block + 20, address_vector = alias_vector + 4 * (aliases + 1);
    uint32_t cursor = address_vector + 4 * (addresses + 1);
    for (uint32_t k = 0; k < addresses; ++k) {
        memcpy(g2h(cursor), h->h_addr_list[k], (size_t)h->h_length);
        gw32(address_vector + 4 * k, cursor);
        cursor += (uint32_t)h->h_length;
    }
    memcpy(g2h(cursor), h->h_name, name);
    gw32(block, cursor);
    cursor += (uint32_t)name;
    for (uint32_t k = 0; k < aliases; ++k) {
        size_t length = strlen(h->h_aliases[k]) + 1;
        memcpy(g2h(cursor), h->h_aliases[k], length);
        gw32(alias_vector + 4 * k, cursor);
        cursor += (uint32_t)length;
    }
    gw32(block + 4, alias_vector);
    gw32(block + 8, (uint32_t)h->h_addrtype);
    gw32(block + 12, (uint32_t)h->h_length);
    gw32(block + 16, address_vector);
    previous = block;
    return block;
}

int s32_host_resolvable(const char *host);
struct hostent *s32_own_host(const char *host);
int s32_address_is_loopback(const void *address, int family);

static uint32_t host_answer(const struct hostent *h)
{
    if (!h) gw32(bridge_lookup("_h_errno"), (uint32_t)h_errno);
    return guest_hostent(h);
}

static pthread_mutex_t resolver = PTHREAD_MUTEX_INITIALIZER;

BRIDGE(b_gethostbyname)
{
    h_errno = HOST_NOT_FOUND;
    pthread_mutex_lock(&resolver);
    struct hostent *own = s32_own_host(AS(c, 0));
    uint32_t result = host_answer(own ? own : s32_host_resolvable(AS(c, 0)) ? gethostbyname(AS(c, 0)) : NULL);
    pthread_mutex_unlock(&resolver);
    R32(c, result);
}

BRIDGE(b_gethostbyaddr)
{
    int family = (int)A(c, 2), known = !s32_network_disabled() || s32_address_is_loopback(AP(c, 0), family);
    h_errno = HOST_NOT_FOUND;
    pthread_mutex_lock(&resolver);
    uint32_t result = host_answer(known ? gethostbyaddr(AP(c, 0), (socklen_t)A(c, 1), family) : NULL);
    pthread_mutex_unlock(&resolver);
    R32(c, result);
}

BRIDGE(b_sched_get_priority_max) { R32(c, (uint32_t)sched_get_priority_max((int)A(c, 0))); }
BRIDGE(b_sched_get_priority_min) { R32(c, (uint32_t)sched_get_priority_min((int)A(c, 0))); }

BRIDGE(b_getpriority)
{
    errno = 0;
    int r = getpriority((int)A(c, 0), (id_t)A(c, 1));
    if (errno) guest_set_errno(errno);
    R32(c, (uint32_t)r);
}
BRIDGE(b_setpriority) { fail(c, setpriority((int)A(c, 0), (id_t)A(c, 1), (int)A(c, 2))); }

BRIDGE(b_creat)
{
    int r = open(s32_new_file(AS(c, 0)), O_CREAT | O_WRONLY | O_TRUNC, (mode_t)A(c, 1));
    if (r < 0) s32_note_refused(AS(c, 0));
    fail(c, r);
}

BRIDGE(b_div)
{
    int32_t n = (int32_t)A(c, 0), d = (int32_t)A(c, 1);
    R64(c, (uint32_t)(n / d) | ((uint64_t)(uint32_t)(n % d) << 32));
}

BRIDGE(b_getwd)
{
    char path[PATH_MAX];
    if (!getcwd(path, sizeof(path))) {
        if (A(c, 0)) strlcpy(g2h(A(c, 0)), strerror(errno), 1024);
        R32(c, 0);
        return;
    }
    s32_show_folder(path, sizeof(path));
    strlcpy(g2h(A(c, 0)), path, 1024);
    R32(c, A(c, 0));
}

#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
BRIDGE(b_tmpnam)
{
    static uint32_t fallback;
    char name[L_tmpnam];
    uint32_t out = A(c, 0);
    if (!tmpnam(name)) {
        R32(c, 0);
        return;
    }
    if (!out) {
        if (!fallback) fallback = gcalloc(1, 1024);
        out = fallback;
    }
    strlcpy(g2h(out), name, 1024);
    R32(c, out);
}
#pragma clang diagnostic pop

static uint32_t thread_string(const char *text)
{
    static __thread uint32_t buffer;
    if (buffer) gfree(buffer);
    buffer = text ? gstrdup(text) : 0;
    return buffer;
}

BRIDGE(b_ecvt)
{
    int decimal = 0, sign = 0;
    char *text = ecvt(AD(c, 0), (int)A(c, 2), &decimal, &sign);
    if (A(c, 3)) gw32(A(c, 3), (uint32_t)decimal);
    if (A(c, 4)) gw32(A(c, 4), (uint32_t)sign);
    R32(c, thread_string(text));
}

BRIDGE(b_fcvt)
{
    int decimal = 0, sign = 0;
    char *text = fcvt(AD(c, 0), (int)A(c, 2), &decimal, &sign);
    if (A(c, 3)) gw32(A(c, 3), (uint32_t)decimal);
    if (A(c, 4)) gw32(A(c, 4), (uint32_t)sign);
    R32(c, thread_string(text));
}

BRIDGE(b_gcvt)
{
    char text[512];
    int digits = (int)A(c, 2);
    if (digits > 400) digits = 400;
    gcvt(AD(c, 0), digits, text);
    strcpy(g2h(A(c, 3)), text);
    R32(c, A(c, 3));
}

BRIDGE(b_finite) { R32(c, isfinite(AD(c, 0)) ? 1 : 0); }

static int log_mask = LOG_UPTO(LOG_NOTICE);
int s32_syslog_masked(uint32_t priority) { return !(log_mask & LOG_MASK(LOG_PRI(priority))); }

BRIDGE(b_setlogmask)
{
    int old = log_mask;
    if (A(c, 0)) log_mask = (int)A(c, 0);
    R32(c, (uint32_t)old);
}

BRIDGE(b_vsyslog)
{
    if (s32_syslog_masked(A(c, 0))) return;
    struct gva va = {A(c, 2)};
    struct s32_buffer text;
    s32_buffer_init(&text);
    s32_format_log(&text, AS(c, 1), &va);
    fprintf(stderr, "%s\n", text.data);
    s32_buffer_free(&text);
}

static size_t wide_length(uint32_t s)
{
    size_t n = 0;
    while (gr32(s + 4 * (uint32_t)n)) ++n;
    return n;
}

static void wide_to_utf8(uint32_t s, size_t count, struct s32_buffer *out)
{
    for (size_t k = 0; k < count; ++k) {
        uint32_t u = gr32(s + 4 * (uint32_t)k);
        char bytes[4];
        size_t n;
        if (u < 0x80) {
            bytes[0] = (char)u;
            n = 1;
        } else if (u < 0x800) {
            bytes[0] = (char)(0xc0 | (u >> 6));
            bytes[1] = (char)(0x80 | (u & 0x3f));
            n = 2;
        } else if (u < 0x10000) {
            bytes[0] = (char)(0xe0 | (u >> 12));
            bytes[1] = (char)(0x80 | ((u >> 6) & 0x3f));
            bytes[2] = (char)(0x80 | (u & 0x3f));
            n = 3;
        } else {
            bytes[0] = (char)(0xf0 | ((u >> 18) & 7));
            bytes[1] = (char)(0x80 | ((u >> 12) & 0x3f));
            bytes[2] = (char)(0x80 | ((u >> 6) & 0x3f));
            bytes[3] = (char)(0x80 | (u & 0x3f));
            n = 4;
        }
        s32_buffer_append(out, bytes, n);
    }
}

static size_t utf8_decode(const unsigned char *s, size_t length, uint32_t *out, size_t limit)
{
    size_t produced = 0, k = 0;
    while (k < length && produced < limit) {
        uint32_t u = s[k];
        size_t extra = u >= 0xf0 ? 3 : u >= 0xe0 ? 2 : u >= 0xc0 ? 1 : 0;
        if (extra) u &= 0x3f >> extra;
        ++k;
        for (size_t n = 0; n < extra && k < length; ++n, ++k) u = (u << 6) | (s[k] & 0x3f);
        out[produced++] = u;
    }
    return produced;
}

size_t s32_wide_length(uint32_t s) { return wide_length(s); }
void s32_wide_to_utf8(uint32_t s, size_t count, struct s32_buffer *out) { wide_to_utf8(s, count, out); }
size_t s32_utf8_decode(const unsigned char *in, size_t length, uint32_t *out, size_t capacity)
{
    return utf8_decode(in, length, out, capacity);
}

BRIDGE(b_vswprintf)
{
    uint32_t out = A(c, 0), capacity = A(c, 1);
    struct s32_buffer format, text;
    s32_buffer_init(&format);
    s32_buffer_init(&text);
    wide_to_utf8(A(c, 2), wide_length(A(c, 2)), &format);
    s32_buffer_append(&format, "", 1);
    struct gva va = {A(c, 3)};
    s32_format(&text, format.data, &va);
    uint32_t *wide = calloc(text.length + 1, 4);
    size_t count = utf8_decode((const unsigned char *)text.data, text.length, wide, text.length);
    int32_t result = (int32_t)count;
    if (capacity) {
        size_t n = count < capacity - 1 ? count : capacity - 1;
        for (size_t k = 0; k < n; ++k) gw32(out + 4 * (uint32_t)k, wide[k]);
        gw32(out + 4 * (uint32_t)n, 0);
    }
    if (count >= capacity) {
        result = -1;
        guest_set_errno(EOVERFLOW);
    }
    free(wide);
    s32_buffer_free(&format);
    s32_buffer_free(&text);
    R32(c, (uint32_t)result);
}

BRIDGE(b_swprintf)
{
    struct gcall inner = *c;
    uint32_t args[4] = {A(c, 0), A(c, 1), A(c, 2), c->sp + 16};
    inner.args = args;
    b_vswprintf(&inner);
    c->eax = inner.eax;
}

BRIDGE(b_swscanf)
{
    struct gva va = {c->sp + 12};
    R32(c, (uint32_t)s32_scan_wide(A(c, 0), NULL, A(c, 1), &va));
}

BRIDGE(b_vswscanf)
{
    struct gva va = {A(c, 2)};
    R32(c, (uint32_t)s32_scan_wide(A(c, 0), NULL, A(c, 1), &va));
}

BRIDGE(b_fputws)
{
    FILE *f = bridge_host_file(A(c, 1));
    struct s32_buffer text;
    s32_buffer_init(&text);
    wide_to_utf8(A(c, 0), wide_length(A(c, 0)), &text);
    size_t written = f ? fwrite(text.data, 1, text.length, f) : 0;
    int ok = f && written == text.length;
    s32_buffer_free(&text);
    R32(c, ok ? 0 : (uint32_t)-1);
}

BRIDGE(b_wcstof)
{
    wchar_t *end = NULL;
    float value = wcstof((const wchar_t *)g2h(A(c, 0)), &end);
    if (A(c, 1)) gw32(A(c, 1), h2g(end));
    RD(c, value);
}

BRIDGE(b_wcstod)
{
    wchar_t *end = NULL;
    double value = wcstod((const wchar_t *)g2h(A(c, 0)), &end);
    if (A(c, 1)) gw32(A(c, 1), h2g(end));
    RD(c, value);
}

BRIDGE(b_wcstol)
{
    wchar_t *end = NULL;
    long value = wcstol((const wchar_t *)g2h(A(c, 0)), &end, (int)A(c, 2));
    if (A(c, 1)) gw32(A(c, 1), h2g(end));
    if (value > INT32_MAX) value = INT32_MAX;
    if (value < INT32_MIN) value = INT32_MIN;
    R32(c, (uint32_t)(int32_t)value);
}

enum { ARCH_INFO_SIZE = 20, SUBTYPE_MASK = 0xff000000u };

static const struct { const char *name; uint32_t type, subtype, order; const char *description; } arch_table[] = {
    {"i386", 7, 3, 1, "Intel 80x86"},
    {"x86_64", 0x01000007, 3, 1, "Intel x86-64"},
    {"x86_64h", 0x01000007, 8, 1, "Intel x86-64h Haswell"},
    {"i486", 7, 4, 1, "Intel 80486"},
    {"i586", 7, 5, 1, "Intel 80586"},
    {"pentium", 7, 5, 1, "Intel Pentium"},
    {"pentpro", 7, 0x16, 1, "Intel Pentium Pro"},
    {"pentIIm3", 7, 0x36, 1, "Intel Pentium II Model 3"},
    {"pentIIm5", 7, 0x56, 1, "Intel Pentium II Model 5"},
    {"pentium4", 7, 0x0a, 1, "Intel Pentium 4"},
    {"ppc", 18, 0, 2, "PowerPC"},
    {"ppc64", 0x01000012, 0, 2, "PowerPC 64-bit"},
    {"ppc601", 18, 1, 2, "PowerPC 601"},
    {"ppc603", 18, 3, 2, "PowerPC 603"},
    {"ppc604", 18, 5, 2, "PowerPC 604"},
    {"ppc604e", 18, 6, 2, "PowerPC 604e"},
    {"ppc750", 18, 9, 2, "PowerPC 750"},
    {"ppc7400", 18, 10, 2, "PowerPC 7400"},
    {"ppc7450", 18, 11, 2, "PowerPC 7450"},
    {"ppc970", 18, 100, 2, "PowerPC 970"},
    {"arm", 12, 0, 1, "ARM"},
    {"arm64", 0x0100000c, 0, 1, "ARM64"},
};
enum { ARCH_COUNT = sizeof arch_table / sizeof arch_table[0] };

static uint32_t arch_infos;

static uint32_t guest_arch_infos(void)
{
    if (!arch_infos) {
        uint32_t t = gcalloc(ARCH_COUNT + 1, ARCH_INFO_SIZE);
        for (int i = 0; i < ARCH_COUNT; i++) {
            uint32_t e = t + i * ARCH_INFO_SIZE;
            gw32(e, gstrdup(arch_table[i].name));
            gw32(e + 4, arch_table[i].type);
            gw32(e + 8, arch_table[i].subtype);
            gw32(e + 12, arch_table[i].order);
            gw32(e + 16, gstrdup(arch_table[i].description));
        }
        arch_infos = t;
    }
    return arch_infos;
}

static uint32_t arch_entry(int i) { return guest_arch_infos() + i * ARCH_INFO_SIZE; }

static uint32_t family_subtype(uint32_t type)
{
    for (int i = 0; i < ARCH_COUNT; i++)
        if (arch_table[i].type == type) return arch_table[i].subtype;
    return 0;
}

BRIDGE(b_NXGetLocalArchInfo) { R32(c, arch_entry(3)); }

BRIDGE(b_NXGetAllArchInfos) { R32(c, guest_arch_infos()); }

static uint32_t arch_from_name(const char *name)
{
    for (int i = 0; i < ARCH_COUNT; i++)
        if (!strcmp(arch_table[i].name, name)) return arch_entry(i);
    return 0;
}

static uint32_t arch_from_type(uint32_t type, uint32_t subtype)
{
    for (int i = 0; i < ARCH_COUNT; i++)
        if (arch_table[i].type == type && (subtype == 0xffffffffu || arch_table[i].subtype == (subtype & ~SUBTYPE_MASK)))
            return arch_entry(i);
    return 0;
}

BRIDGE(b_NXGetArchInfoFromName) { R32(c, A(c, 0) ? arch_from_name((const char *)g2h(A(c, 0))) : 0); }

BRIDGE(b_NXGetArchInfoFromCpuType) { R32(c, arch_from_type(A(c, 0), A(c, 1))); }

BRIDGE(b_NXFreeArchInfo) { R32(c, 0); }

static uint32_t best_fat_arch(uint32_t type, uint32_t subtype, uint32_t archs, uint32_t count, uint32_t stride)
{
    subtype &= ~SUBTYPE_MASK;
    uint32_t family = family_subtype(type), general = 0, any = 0;
    for (uint32_t i = 0; i < count; i++) {
        uint32_t a = archs + i * stride, t = gr32(a), s = gr32(a + 4) & ~SUBTYPE_MASK;
        if (t != type) continue;
        if (s == subtype) return a;
        if (s == family && !general) general = a;
        if (!any) any = a;
    }
    if (general) return general;
    return (type & 0x00ffffffu) == 7 ? any : 0;
}

BRIDGE(b_NXFindBestFatArch) { R32(c, best_fat_arch(A(c, 0), A(c, 1), A(c, 2), A(c, 3), 20)); }

BRIDGE(b_NXFindBestFatArch_64) { R32(c, best_fat_arch(A(c, 0), A(c, 1), A(c, 2), A(c, 3), 32)); }

static uint32_t combine_subtypes(uint32_t type, uint32_t a, uint32_t b)
{
    uint32_t family = family_subtype(type);
    if (a == b || b == family) return a;
    if (a == family) return b;
    return 0xffffffffu;
}

BRIDGE(b_NXCombineCpuSubtypes) { R32(c, combine_subtypes(A(c, 0), A(c, 1), A(c, 2))); }

BRIDGE(b_host_page_size)
{
    if (A(c, 1)) gw32(A(c, 1), GMEM_PAGE);
    R32(c, KERN_SUCCESS);
}

BRIDGE(b_host_statistics)
{
    mach_msg_type_number_t count = A(c, 3) ? gr32(A(c, 3)) : 0;
    host_t host = mach_host_self();
    kern_return_t r = host_statistics(host, (host_flavor_t)A(c, 1), (host_info_t)AP(c, 2), &count);
    mach_port_deallocate(mach_task_self(), host);
    if (r == KERN_SUCCESS && A(c, 1) == HOST_VM_INFO) {
        for (uint32_t k = 0; k < count; ++k) {
            if (k >= 4 && k != offsetof(struct vm_statistics, purgeable_count) / 4 &&
                k != offsetof(struct vm_statistics, speculative_count) / 4)
                continue;
            uint64_t pages = (uint64_t)gr32(A(c, 2) + 4 * k) * (vm_kernel_page_size / GMEM_PAGE);
            gw32(A(c, 2) + 4 * k, pages > UINT32_MAX ? UINT32_MAX : (uint32_t)pages);
        }
    }
    if (A(c, 3)) gw32(A(c, 3), count);
    R32(c, (uint32_t)r);
}

/* The kernel answers TASK_BASIC_INFO_64 in the 32-bit layout on arm64, and with the size of this process. */
static kern_return_t task_basic(uint32_t flavor, uint32_t out, mach_msg_type_number_t *count)
{
    int narrow = flavor == TASK_BASIC_INFO_32 || flavor == TASK_BASIC2_INFO_32;
    uint32_t words = narrow ? 8 : flavor == MACH_TASK_BASIC_INFO ? 12 : 10;
    if (*count < words) return KERN_INVALID_ARGUMENT;
    mach_task_basic_info_data_t info;
    mach_msg_type_number_t n = MACH_TASK_BASIC_INFO_COUNT;
    kern_return_t r = task_info(mach_task_self(), MACH_TASK_BASIC_INFO, (task_info_t)&info, &n);
    if (r != KERN_SUCCESS) return r;
    uint64_t size = gmem_mapped_size(), resident = info.resident_size < size ? info.resident_size : size;
    uint64_t most = info.resident_size_max < size ? info.resident_size_max : size;
    uint32_t times[4] = {(uint32_t)info.user_time.seconds, (uint32_t)info.user_time.microseconds,
                         (uint32_t)info.system_time.seconds, (uint32_t)info.system_time.microseconds};
    if (flavor == TASK_BASIC2_INFO_32) resident = most;
    if (narrow) {
        gw32(out, (uint32_t)info.suspend_count);
        gw32(out + 4, size > UINT32_MAX ? UINT32_MAX : (uint32_t)size);
        gw32(out + 8, resident > UINT32_MAX ? UINT32_MAX : (uint32_t)resident);
        memcpy(gp(out + 12), times, sizeof(times));
        gw32(out + 28, (uint32_t)info.policy);
    } else if (flavor == MACH_TASK_BASIC_INFO) {
        gw64(out, size);
        gw64(out + 8, resident);
        gw64(out + 16, most);
        memcpy(gp(out + 24), times, sizeof(times));
        gw32(out + 40, (uint32_t)info.policy);
        gw32(out + 44, (uint32_t)info.suspend_count);
    } else {
        gw32(out, (uint32_t)info.suspend_count);
        gw64(out + 4, size);
        gw64(out + 12, resident);
        memcpy(gp(out + 20), times, sizeof(times));
        gw32(out + 36, (uint32_t)info.policy);
    }
    *count = words;
    return KERN_SUCCESS;
}

BRIDGE(b_task_info)
{
    if (A(c, 1) == TASK_DYLD_INFO) {
        if (A(c, 3) && gr32(A(c, 3)) < TASK_DYLD_INFO_COUNT) {
            R32(c, KERN_INVALID_ARGUMENT);
            return;
        }
        uint32_t out = A(c, 2);
        gw64(out, s32_dyld_all_image_infos());
        gw64(out + 8, 0x100);
        gw32(out + 16, TASK_DYLD_ALL_IMAGE_INFO_32);
        if (A(c, 3)) gw32(A(c, 3), TASK_DYLD_INFO_COUNT);
        R32(c, KERN_SUCCESS);
        return;
    }
    mach_msg_type_number_t count = A(c, 3) ? gr32(A(c, 3)) : 0;
    uint32_t flavor = A(c, 1);
    kern_return_t r;
    switch (flavor) {
        case TASK_BASIC_INFO_32: case TASK_BASIC2_INFO_32: case 5: case 18: case MACH_TASK_BASIC_INFO:
            r = task_basic(flavor, A(c, 2), &count);
            break;
        default:
            r = task_info(mach_task_self(), flavor, (task_info_t)AP(c, 2), &count);
            if (r == KERN_SUCCESS && flavor == TASK_VM_INFO && count >= 4) {
                gw64(A(c, 2), gmem_mapped_size());
                gw32(A(c, 2) + 12, GMEM_PAGE);
            }
    }
    if (A(c, 3)) gw32(A(c, 3), count);
    R32(c, (uint32_t)r);
}

BRIDGE(b_thread_info)
{
    mach_msg_type_number_t count = A(c, 3) ? gr32(A(c, 3)) : 0;
    kern_return_t r = thread_info((thread_act_t)A(c, 0), (thread_flavor_t)A(c, 1), (thread_info_t)AP(c, 2), &count);
    if (A(c, 3)) gw32(A(c, 3), count);
    R32(c, (uint32_t)r);
}

BRIDGE(b_thread_policy_set)
{
    thread_policy_t policy = AP(c, 2);
    thread_time_constraint_policy_data_t host;
    if (A(c, 1) == THREAD_TIME_CONSTRAINT_POLICY && policy && A(c, 3) >= THREAD_TIME_CONSTRAINT_POLICY_COUNT) {
        memcpy(&host, policy, sizeof(host));
        host.period = (uint32_t)s32_time_to_host(host.period);
        host.computation = (uint32_t)s32_time_to_host(host.computation);
        host.constraint = (uint32_t)s32_time_to_host(host.constraint);
        policy = (thread_policy_t)&host;
    }
    R32(c, (uint32_t)thread_policy_set((thread_act_t)A(c, 0), (thread_policy_flavor_t)A(c, 1), policy, A(c, 3)));
}

BRIDGE(b_thread_policy_get)
{
    mach_msg_type_number_t count = A(c, 3) ? gr32(A(c, 3)) : 0;
    boolean_t get_default = A(c, 4) ? (boolean_t)gr32(A(c, 4)) : 0;
    kern_return_t r = thread_policy_get((thread_act_t)A(c, 0), (thread_policy_flavor_t)A(c, 1),
                                        (thread_policy_t)AP(c, 2), &count, &get_default);
    if (!r && A(c, 1) == THREAD_TIME_CONSTRAINT_POLICY && count >= THREAD_TIME_CONSTRAINT_POLICY_COUNT)
        for (int k = 0; k < 3; ++k) gw32(A(c, 2) + k * 4, (uint32_t)s32_time_to_guest(gr32(A(c, 2) + k * 4)));
    if (A(c, 3)) gw32(A(c, 3), count);
    if (A(c, 4)) gw32(A(c, 4), (uint32_t)get_default);
    R32(c, (uint32_t)r);
}

BRIDGE(b_vm_allocate)
{
    uint32_t out = A(c, 1), size = A(c, 2), flags = A(c, 3);
    if (s32_other_task(A(c, 0))) {
        R32(c, KERN_FAILURE);
        return;
    }
    if (!out || !size) {
        if (out) gw32(out, 0);
        R32(c, out ? KERN_SUCCESS : KERN_INVALID_ARGUMENT);
        return;
    }
    if (!(flags & VM_FLAGS_ANYWHERE)) {
        uint32_t address = gr32(out) & ~(uint32_t)(GMEM_PAGE - 1);
        kern_return_t r = s32_claim(address, size, GPROT_RW, flags & VM_FLAGS_OVERWRITE);
        if (r == KERN_SUCCESS) gw32(out, address);
        R32(c, (uint32_t)r);
        return;
    }
    uint32_t host_page = (uint32_t)gmem_host_page(), hint = 0;
    /* only from the start of a host page can another program map it too */
    uint32_t span = (size + host_page - 1) & ~(host_page - 1);
    if (span >= size) {
        hint = gmem_reserve(0, span, host_page, GPROT_NONE, 0);
        if (hint) gmem_forget(hint, span);
    }
    uint32_t result = gmem_map(hint, size, GPROT_RW, 0);
    uint32_t used = (size + GMEM_PAGE - 1) & ~(uint32_t)(GMEM_PAGE - 1);
    if (hint && result == hint && host_page > GMEM_PAGE) {
        /* one fresh piece: a memory entry ends at the first seam */
        mmap(g2h(result), span, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE | MAP_FIXED, S32_VM(S32_VM_GUEST), 0);
        if (span > used) gmem_spare(result + used, span - used);
    }
    if (!result) {
        R32(c, KERN_NO_SPACE);
        return;
    }
    gw32(out, result);
    R32(c, KERN_SUCCESS);
}

static void protect_range(struct gcall *c, uint32_t address, uint32_t size, uint32_t prot)
{
    if (s32_other_task(A(c, 0))) {
        R32(c, (uint32_t)s32_other_protect(A(c, 0), address, size, (int)prot));
        return;
    }
    if (!size) {
        R32(c, KERN_SUCCESS);
        return;
    }
    if (open_files(address, size, (int)prot)) {
        R32(c, KERN_PROTECTION_FAILURE);
        return;
    }
    int failed = gmem_protect(address, size, (int)prot & GPROT_RWX);
    if (!failed && prot & GPROT_X) fixes_executable(address, size);
    R32(c, failed ? KERN_INVALID_ADDRESS : KERN_SUCCESS);
}

BRIDGE(b_vm_protect) { protect_range(c, A(c, 1), A(c, 2), A(c, 4)); }
BRIDGE(b_mach_vm_protect) { protect_range(c, A(c, 1), A(c, 3), A(c, 6)); }

static kern_return_t guest_region(uint32_t *address, uint32_t *size, int *prot)
{
    uint64_t page = *address & ~(uint32_t)(GMEM_PAGE - 1);
    while (page < GMEM_RUNTIME_END && gmem_page_prot((uint32_t)page) < 0) page += GMEM_PAGE;
    if (page >= GMEM_RUNTIME_END) return KERN_INVALID_ADDRESS;
    *prot = gmem_page_prot((uint32_t)page);
    uint64_t end = page + GMEM_PAGE;
    if (page == (*address & ~(uint32_t)(GMEM_PAGE - 1)))
        while (page && gmem_page_prot((uint32_t)page - GMEM_PAGE) == *prot) page -= GMEM_PAGE;
    while (end < GMEM_RUNTIME_END && gmem_page_prot((uint32_t)end) == *prot) end += GMEM_PAGE;
    *address = (uint32_t)page;
    *size = (uint32_t)(end - page);
    return KERN_SUCCESS;
}

static kern_return_t region_info(uint32_t flavor, uint32_t info, uint32_t count_out, int prot)
{
    uint32_t count = count_out ? gr32(count_out) : 0;
    uint32_t needed = flavor == VM_REGION_BASIC_INFO_64 ? 9 : flavor == VM_REGION_BASIC_INFO ? 8 : 0;
    if (!needed) return KERN_INVALID_ARGUMENT;
    if (count < needed || !info) return KERN_INVALID_ARGUMENT;
    memset(g2h(info), 0, needed * 4);
    gw32(info, (uint32_t)prot);
    gw32(info + 4, VM_PROT_ALL);
    gw32(info + 8, VM_INHERIT_COPY);
    gw32(count_out, needed);
    return KERN_SUCCESS;
}

static void region(struct gcall *c, int wide, uint32_t address_in, uint32_t size_out, uint32_t flavor,
                   uint32_t info, uint32_t count_out, uint32_t object_out)
{
    uint32_t address = gr32(address_in), size = 0;
    int prot = 0;
    kern_return_t r = s32_other_task(A(c, 0)) ? s32_other_region(A(c, 0), &address, &size, &prot) : guest_region(&address, &size, &prot);
    if (r == KERN_SUCCESS) r = region_info(flavor, info, count_out, prot);
    if (r == KERN_SUCCESS) {
        if (wide) {
            gw64(address_in, address);
            gw64(size_out, size);
        } else {
            gw32(address_in, address);
            gw32(size_out, size);
        }
        if (object_out) gw32(object_out, MACH_PORT_NULL);
    }
    R32(c, (uint32_t)r);
}

BRIDGE(b_vm_region) { region(c, 0, A(c, 1), A(c, 2), A(c, 3), A(c, 4), A(c, 5), A(c, 6)); }
BRIDGE(b_mach_vm_region) { region(c, 1, A(c, 1), A(c, 2), A(c, 3), A(c, 4), A(c, 5), A(c, 6)); }

BRIDGE(b_vm_deallocate)
{
    uint64_t start = A(c, 1), end = start + A(c, 2);
    if (s32_other_task(A(c, 0))) {
        R32(c, KERN_FAILURE);
        return;
    }
    if (end > UINT64_C(0x100000000)) {
        R32(c, KERN_INVALID_ARGUMENT);
        return;
    }
    if (end > start) release_known(start, end);
    R32(c, KERN_SUCCESS);
}

static int ipc_disabled(void)
{
    static int cached = -1;
    if (cached < 0) cached = getenv("S32_NO_IPC") != NULL;
    return cached;
}

BRIDGE(b_bootstrap_look_up)
{
    mach_port_t port = MACH_PORT_NULL;
    kern_return_t r = ipc_disabled() ? BOOTSTRAP_UNKNOWN_SERVICE : bootstrap_look_up(A(c, 0), AS(c, 1), &port);
    if (A(c, 2)) gw32(A(c, 2), port);
    R32(c, (uint32_t)r);
}

BRIDGE(b_bootstrap_check_in)
{
    mach_port_t port = MACH_PORT_NULL;
    kern_return_t r = ipc_disabled() ? BOOTSTRAP_UNKNOWN_SERVICE : bootstrap_check_in(A(c, 0), AS(c, 1), &port);
    if (A(c, 2)) gw32(A(c, 2), port);
    R32(c, (uint32_t)r);
}

static int message_is_portable(uint32_t message, uint32_t size)
{
    uint32_t bits = gr32(message);
    if (!(bits & MACH_MSGH_BITS_COMPLEX)) return 1;
    if (size < sizeof(mach_msg_header_t) + 4) return 0;
    uint32_t count = gr32(message + sizeof(mach_msg_header_t));
    uint32_t at = message + sizeof(mach_msg_header_t) + 4;
    for (uint32_t k = 0; k < count; ++k) {
        if (at + 12 > message + size) return 0;
        uint8_t type = gr8(at + 11);
        if (type != MACH_MSG_PORT_DESCRIPTOR) return 0;
        at += 12;
    }
    return 1;
}

BRIDGE(b_mach_msg)
{
    uint32_t message = A(c, 0);
    mach_msg_option_t option = (mach_msg_option_t)A(c, 1);
    if ((option & MACH_SEND_MSG) && message && !message_is_portable(message, A(c, 2))) {
        s32_warn("mach_msg: out-of-line descriptors are not supported (id %d)", (int)gr32(message + 20));
        R32(c, MACH_SEND_INVALID_TYPE);
        return;
    }
    int point = (option & MACH_RCV_MSG) ? bridge_cancel_point_begin() : 0;
    mach_msg_return_t r = mach_msg(gp(message), option, A(c, 2), A(c, 3), A(c, 4), A(c, 5), A(c, 6));
    bridge_cancel_point_end(point);
    R32(c, (uint32_t)r);
}

BRIDGE(b_mach_port_allocate)
{
    mach_port_t port = MACH_PORT_NULL;
    kern_return_t r = mach_port_allocate(mach_task_self(), (mach_port_right_t)A(c, 1), &port);
    if (A(c, 2)) gw32(A(c, 2), port);
    R32(c, (uint32_t)r);
}

BRIDGE(b_mach_port_insert_right)
{
    R32(c, (uint32_t)mach_port_insert_right(mach_task_self(), A(c, 1), A(c, 2), (mach_msg_type_name_t)A(c, 3)));
}

BRIDGE(b_mach_port_destroy) { R32(c, (uint32_t)mach_port_destroy(mach_task_self(), A(c, 1))); }

BRIDGE(b_mach_port_mod_refs)
{
    R32(c, (uint32_t)mach_port_mod_refs(mach_task_self(), A(c, 1), (mach_port_right_t)A(c, 2),
                                        (mach_port_delta_t)A(c, 3)));
}

BRIDGE(b_mach_msg_destroy)
{
    if (A(c, 0) && message_is_portable(A(c, 0), gr32(A(c, 0) + 4))) mach_msg_destroy(g2h(A(c, 0)));
}

static const struct bridge_def defs[] = {
    BFN("_mmap", b_mmap),
    BFN("_mmap$UNIX2003", b_mmap_unix2003),
    BFN("_map_fd", b_map_fd),
    BFN("_munmap", b_munmap),
    BFN("_mprotect", b_mprotect),
    BFN("_msync", b_msync),
    BFN("_madvise", b_madvise),
    BFN("_posix_madvise", b_madvise),
    BFN("_shm_open", b_shm_open),
    BFN("_shm_unlink", b_shm_unlink),
    BFN("_shmget", b_shmget),
    BFN("_shmat", b_shmat),
    BFN("_shmdt", b_shmdt),
    BFN("_shmctl", b_shmctl),
    BFN("_shmctl$UNIX2003", b_shmctl_unix2003),
    BFN("_sem_open", b_sem_open),
    BFN("_sem_close", b_sem_close),
    BFN("_sem_unlink", b_sem_unlink),
    BFN("_sem_post", b_sem_post),
    BFN("_sem_wait", b_sem_wait),
    BFN("_sem_trywait", b_sem_trywait),
    BFN("_sem_getvalue", b_sem_getvalue),
    BFN("_sem_init", b_sem_unnamed),
    BFN("_sem_destroy", b_sem_unnamed),
    BFN("_fnmatch", b_fnmatch),
    BFN("_glob", b_glob),
    BFN("_glob$INODE64", b_glob),
    BFN("_glob_b", b_glob_b),
    BFN("_glob_b$INODE64", b_glob_b),
    BFN("_globfree", b_globfree),
    BFN("_aio_read", b_aio_read),
    BFN("_aio_write", b_aio_write),
    BFN("_aio_fsync", b_aio_fsync),
    BFN("_lio_listio", b_lio_listio),
    BFN("_aio_error", b_aio_error),
    BFN("_aio_return", b_aio_return),
    BFN("_aio_suspend", b_aio_suspend),
    BFN("_aio_cancel", b_aio_cancel),
    BFN("_socket", b_socket),
    BFN("_connect", b_connect),
    BFN("_bind", b_bind),
    BFN("_listen", b_listen),
    BFN("_accept", b_accept),
    BFN("_shutdown", b_shutdown),
    BFN("_send", b_send),
    BFN("_recv", b_recv),
    BFN("_sendto", b_sendto),
    BFN("_recvfrom", b_recvfrom),
    BFN("_setsockopt", b_setsockopt),
    BFN("_getsockopt", b_getsockopt),
    BFN("_getsockname", b_getsockname),
    BFN("_getpeername", b_getpeername),
    BFN("_inet_addr", b_inet_addr),
    BFN("_inet_ntoa", b_inet_ntoa),
    BFN("_htonl", b_htonl),
    BFN("_ntohl", b_htonl),
    BFN("_htons", b_htons),
    BFN("_ntohs", b_htons),
    BFN("_gethostbyname", b_gethostbyname),
    BFN("_gethostbyaddr", b_gethostbyaddr),
    BFN("_sched_get_priority_max", b_sched_get_priority_max),
    BFN("_sched_get_priority_min", b_sched_get_priority_min),
    BFN("_getpriority", b_getpriority),
    BFN("_setpriority", b_setpriority),
    BFN("_creat", b_creat),
    BFN("_div", b_div),
    BFN("_ldiv", b_div),
    BFN("_getwd", b_getwd),
    BFN("_tmpnam", b_tmpnam),
    BFN("_ecvt", b_ecvt),
    BFN("_fcvt", b_fcvt),
    BFN("_gcvt", b_gcvt),
    BFN("_finite", b_finite),
    BFN("_setlogmask", b_setlogmask),
    BFN("_vsyslog", b_vsyslog),
    BFN("_vswprintf", b_vswprintf),
    BFN("_swprintf", b_swprintf),
    BFN("_swscanf", b_swscanf),
    BFN("_vswscanf", b_vswscanf),
    BFN("_fputws", b_fputws),
    BFN("_wcstof", b_wcstof),
    BFN("_wcstod", b_wcstod),
    BFN("_wcstol", b_wcstol),
    BFN("_NXGetLocalArchInfo", b_NXGetLocalArchInfo),
    BFN("_NXGetAllArchInfos", b_NXGetAllArchInfos),
    BFN("_NXGetArchInfoFromName", b_NXGetArchInfoFromName),
    BFN("_NXGetArchInfoFromCpuType", b_NXGetArchInfoFromCpuType),
    BFN("_NXFreeArchInfo", b_NXFreeArchInfo),
    BFN("_NXFindBestFatArch", b_NXFindBestFatArch),
    BFN("_NXFindBestFatArch_64", b_NXFindBestFatArch_64),
    BFN("_NXCombineCpuSubtypes", b_NXCombineCpuSubtypes),
    BFN("_host_page_size", b_host_page_size),
    BFN("_host_statistics", b_host_statistics),
    BFN("_task_info", b_task_info),
    BFN("_thread_info", b_thread_info),
    BFN("_thread_policy_set", b_thread_policy_set),
    BFN("_thread_policy_get", b_thread_policy_get),
    BFN("_vm_allocate", b_vm_allocate),
    BFN("_vm_deallocate", b_vm_deallocate),
    BFN("_vm_protect", b_vm_protect),
    BFN("_mach_vm_protect", b_mach_vm_protect),
    BFN("_vm_region", b_vm_region),
    BFN("_vm_region_64", b_vm_region),
    BFN("_mach_vm_region", b_mach_vm_region),
    BFN("_bootstrap_look_up", b_bootstrap_look_up),
    BFN("_bootstrap_check_in", b_bootstrap_check_in),
    BFN("_mach_msg", b_mach_msg),
    BFN("_mach_port_allocate", b_mach_port_allocate),
    BFN("_mach_port_insert_right", b_mach_port_insert_right),
    BFN("_mach_port_destroy", b_mach_port_destroy),
    BFN("_mach_port_mod_refs", b_mach_port_mod_refs),
    BFN("_mach_msg_destroy", b_mach_msg_destroy),
};

void bridge_posix_register(void)
{
    s32_fork_lock(&mappings_lock, 1);
    bridge_register(defs, sizeof(defs) / sizeof(defs[0]));
}
