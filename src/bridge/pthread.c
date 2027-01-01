#include "bridge.h"
#include "gabi.h"
#include "handles.h"
#include "../host.h"
#include "../log.h"
#include "../fork_locks.h"

#include <errno.h>
#include <libkern/OSAtomic.h>
#include <mach/mach.h>
#include <pthread.h>
#include <pthread/qos.h>
#include <sched.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

enum {
    MUTEX_SIG_INIT = 0x32aaaba7,
    MUTEX_SIG_ERRORCHECK = 0x32aaaba1,
    MUTEX_SIG_RECURSIVE = 0x32aaaba2,
    MUTEX_SIG_FIRSTFIT = 0x32aaaba3,
    COND_SIG_INIT = 0x3cb0b1bb,
    RWLOCK_SIG_INIT = 0x2da8b3b4,
    ONCE_SIG_INIT = 0x30b1bcba,
    OWN_MUTEX = 0x4d555458,
    OWN_COND = 0x434f4e44,
    OWN_RWLOCK = 0x52574c4b,
    ATTR_SIG = 0x54485244,
    ATTR_STACKADDR = 16, /* its upper end */
    ATTR_QOS = 36, /* the class, and 256 times the relative priority */
    MUTEXATTR_SIG = 0x4d415452,
    MUTEXATTR_TYPE = 4,
    MUTEXATTR_POLICY = 5,
    KEY_COUNT = 256,
};

enum { KIND_MUTEX = 1, KIND_COND, KIND_RWLOCK };

struct object {
    uint32_t guest;
    int kind;
    struct object *next;
    union {
        pthread_mutex_t mutex;
        pthread_cond_t cond;
        pthread_rwlock_t rwlock;
    } host;
};

static struct object *objects[4096];
static struct object *spare_objects;
static pthread_mutex_t objects_lock = PTHREAD_MUTEX_INITIALIZER;

static const uint32_t own[] = {0, OWN_MUTEX, OWN_COND, OWN_RWLOCK};

static void *lookup_object(uint32_t guest, int kind)
{
    for (struct object *o = __atomic_load_n(&objects[(guest >> 2) & 4095], __ATOMIC_ACQUIRE); o;
         o = __atomic_load_n(&o->next, __ATOMIC_ACQUIRE)) {
        if (__atomic_load_n(&o->guest, __ATOMIC_ACQUIRE) == guest && o->kind == kind) return &o->host;
    }
    return NULL;
}

static struct object *new_object(uint32_t guest, int kind, int mutex_type)
{
    struct object *o = spare_objects;
    if (o) spare_objects = o->next;
    else o = calloc(1, sizeof(*o));
    o->kind = kind;
    if (kind == KIND_MUTEX) {
        pthread_mutexattr_t attr;
        pthread_mutexattr_init(&attr);
        pthread_mutexattr_settype(&attr, mutex_type);
        pthread_mutex_init(&o->host.mutex, &attr);
        pthread_mutexattr_destroy(&attr);
        gw32(guest + 4, (uint32_t)mutex_type);
        gw32(guest + 8, 0);
        gw32(guest, OWN_MUTEX);
    } else if (kind == KIND_COND) {
        pthread_cond_init(&o->host.cond, NULL);
        gw32(guest, OWN_COND);
    } else {
        pthread_rwlock_init(&o->host.rwlock, NULL);
        gw32(guest, OWN_RWLOCK);
    }
    struct object **head = &objects[(guest >> 2) & 4095];
    __atomic_store_n(&o->next, *head, __ATOMIC_RELEASE);
    __atomic_store_n(&o->guest, guest, __ATOMIC_RELEASE);
    __atomic_store_n(head, o, __ATOMIC_RELEASE);
    return o;
}

enum { QUARANTINE = 1024 };
static struct object *quarantined[QUARANTINE];
static unsigned quarantine_next;

static void quarantine(struct object *o)
{
    struct object *old = quarantined[quarantine_next];
    quarantined[quarantine_next] = o;
    quarantine_next = (quarantine_next + 1) % QUARANTINE;
    if (old) {
        old->next = spare_objects;
        spare_objects = old;
    }
}

static int remove_object(uint32_t guest, int kind, int force)
{
    struct object **link = &objects[(guest >> 2) & 4095];
    while (*link) {
        struct object *o = *link;
        if (o->guest == guest && o->kind == kind) {
            int r = kind == KIND_MUTEX  ? pthread_mutex_destroy(&o->host.mutex)
                    : kind == KIND_COND ? pthread_cond_destroy(&o->host.cond)
                                        : pthread_rwlock_destroy(&o->host.rwlock);
            if (r == EBUSY && !force) return r;
            __atomic_store_n(link, o->next, __ATOMIC_RELEASE);
            __atomic_store_n(&o->guest, 0, __ATOMIC_RELEASE);
            quarantine(o);
            return 0;
        }
        link = &o->next;
    }
    return 0;
}

static void reset_object(uint32_t guest, int kind, int mutex_type)
{
    s32_lock(&objects_lock);
    remove_object(guest, kind, 1);
    new_object(guest, kind, mutex_type);
    s32_unlock(&objects_lock);
}

static int initializer(uint32_t sig, int kind, int *mutex_type)
{
    *mutex_type = PTHREAD_MUTEX_NORMAL;
    if (kind == KIND_COND) return sig == COND_SIG_INIT;
    if (kind == KIND_RWLOCK) return sig == RWLOCK_SIG_INIT;
    if (sig == MUTEX_SIG_RECURSIVE) *mutex_type = PTHREAD_MUTEX_RECURSIVE;
    else if (sig == MUTEX_SIG_ERRORCHECK) *mutex_type = PTHREAD_MUTEX_ERRORCHECK;
    else if (sig != MUTEX_SIG_INIT && sig != MUTEX_SIG_FIRSTFIT) return 0;
    return 1;
}

static void *find_or_create(uint32_t guest, int kind)
{
    void *host = NULL;
    if (__atomic_load_n((uint32_t *)g2h(guest), __ATOMIC_ACQUIRE) == own[kind]) host = lookup_object(guest, kind);
    if (host) return host;
    s32_lock(&objects_lock);
    uint32_t sig = gr32(guest);
    int mutex_type;
    if (sig == own[kind]) {
        host = lookup_object(guest, kind);
        if (!host) host = &new_object(guest, kind, (int)gr32(guest + 4))->host;
    } else if (initializer(sig, kind, &mutex_type)) {
        remove_object(guest, kind, 1);
        host = &new_object(guest, kind, mutex_type)->host;
    }
    s32_unlock(&objects_lock);
    return host;
}

static int destroy_object(uint32_t guest, int kind)
{
    int mutex_type, r = 0;
    s32_lock(&objects_lock);
    uint32_t sig = gr32(guest);
    if (sig == own[kind] || initializer(sig, kind, &mutex_type)) r = remove_object(guest, kind, sig != own[kind]);
    else r = EINVAL;
    if (!r) gw32(guest, 0);
    s32_unlock(&objects_lock);
    return r;
}

static pthread_mutex_t *guest_mutex(uint32_t guest)
{
    return find_or_create(guest, KIND_MUTEX);
}

BRIDGE(b_mutex_init)
{
    uint32_t attr = A(c, 1);
    int type = PTHREAD_MUTEX_NORMAL;
    if (attr && gr32(attr) != MUTEXATTR_SIG) {
        R32(c, EINVAL);
        return;
    }
    if (attr) type = gr8(attr + MUTEXATTR_TYPE);
    reset_object(A(c, 0), KIND_MUTEX, type);
    R32(c, 0);
}
BRIDGE(b_mutex_destroy) { R32(c, (uint32_t)destroy_object(A(c, 0), KIND_MUTEX)); }
static uint32_t note_owner(uint32_t guest, int r)
{
    if (gr32(guest + 4) != PTHREAD_MUTEX_ERRORCHECK) return (uint32_t)r;
    uint32_t *owner = g2h(guest + 8), self = gthread_attach()->tsd;
    if (r == EBUSY && __atomic_load_n(owner, __ATOMIC_RELAXED) == self) return EDEADLK;
    if (!r) __atomic_store_n(owner, self, __ATOMIC_RELAXED);
    return (uint32_t)r;
}
static uint32_t lock_on_main(void *mutex) { return (uint32_t)s32_main_lock(mutex); }
static uint32_t l_mutex_lock(const uint32_t *a)
{
    pthread_mutex_t *m = guest_mutex(a[0]);
    if (!m) return EINVAL;
    int r = pthread_mutex_trylock(m);
    if (r == EBUSY) r = gr32(a[0] + 4) != PTHREAD_MUTEX_ERRORCHECK && pthread_main_np() ? (int)cpu_leaf_work(lock_on_main, m) : pthread_mutex_lock(m);
    return note_owner(a[0], r);
}
static uint32_t l_mutex_trylock(const uint32_t *a)
{
    pthread_mutex_t *m = guest_mutex(a[0]);
    return m ? note_owner(a[0], pthread_mutex_trylock(m)) : EINVAL;
}
static uint32_t l_mutex_unlock(const uint32_t *a)
{
    pthread_mutex_t *m = guest_mutex(a[0]);
    if (!m) return EINVAL;
    if (gr32(a[0] + 4) == PTHREAD_MUTEX_ERRORCHECK) {
        uint32_t self = gthread_attach()->tsd;
        __atomic_compare_exchange_n((uint32_t *)g2h(a[0] + 8), &self, 0, 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED);
    }
    int r = pthread_mutex_unlock(m);
    if (__builtin_expect(__atomic_load_n(&s32_main_wants, __ATOMIC_RELAXED) == m, 0)) s32_main_unlocked();
    return (uint32_t)r;
}
BRIDGE(b_mutex_lock) { R32(c, l_mutex_lock(c->args)); }
BRIDGE(b_mutex_trylock) { R32(c, l_mutex_trylock(c->args)); }
BRIDGE(b_mutex_unlock) { R32(c, l_mutex_unlock(c->args)); }

static int mutexattr_ok(struct gcall *c)
{
    if (A(c, 0) && gr32(A(c, 0)) == MUTEXATTR_SIG) return 1;
    R32(c, EINVAL);
    return 0;
}

BRIDGE(b_mutexattr_init) { gw32(A(c, 0), MUTEXATTR_SIG); gw32(A(c, 0) + 4, 0); gw32(A(c, 0) + 8, 0); R32(c, 0); }
BRIDGE(b_mutexattr_destroy)
{
    if (!mutexattr_ok(c)) return;
    gw32(A(c, 0), 0);
    R32(c, 0);
}
BRIDGE(b_mutexattr_settype)
{
    if (!mutexattr_ok(c)) return;
    if (A(c, 1) > PTHREAD_MUTEX_RECURSIVE) {
        R32(c, EINVAL);
        return;
    }
    gw8(A(c, 0) + MUTEXATTR_TYPE, (uint8_t)A(c, 1));
    R32(c, 0);
}
BRIDGE(b_mutexattr_gettype)
{
    if (!mutexattr_ok(c)) return;
    gw32(A(c, 1), gr8(A(c, 0) + MUTEXATTR_TYPE));
    R32(c, 0);
}
BRIDGE(b_attr_noop) { R32(c, 0); }

static pthread_cond_t *guest_cond(uint32_t guest)
{
    return find_or_create(guest, KIND_COND);
}

BRIDGE(b_cond_init) { reset_object(A(c, 0), KIND_COND, 0); R32(c, 0); }
BRIDGE(b_cond_destroy) { R32(c, (uint32_t)destroy_object(A(c, 0), KIND_COND)); }
BRIDGE(b_cond_signal)
{
    pthread_cond_t *cond = guest_cond(A(c, 0));
    if (cond) s32_main_cond_signal(cond);
    R32(c, cond ? (uint32_t)pthread_cond_signal(cond) : EINVAL);
}
BRIDGE(b_cond_broadcast)
{
    pthread_cond_t *cond = guest_cond(A(c, 0));
    if (cond) s32_main_cond_signal(cond);
    R32(c, cond ? (uint32_t)pthread_cond_broadcast(cond) : EINVAL);
}
static __thread int guest_created;
static __thread int guest_cancel_disabled;
static __thread int guest_cancel_async;

int bridge_cancel_point_begin(void)
{
    if (!guest_created || guest_cancel_disabled) return 0;
    pthread_setcancelstate(PTHREAD_CANCEL_ENABLE, NULL);
    return 1;
}

void bridge_cancel_point_end(int enabled)
{
    if (enabled) pthread_setcancelstate(PTHREAD_CANCEL_DISABLE, NULL);
}

/* One wait for a condition: until a signal, an absolute time, or for so long */
struct cond_wait {
    pthread_cond_t *cond;
    pthread_mutex_t *mutex;
    enum { NO_LIMIT, A_TIME, SO_LONG } limit;
    struct timespec time;
    uint64_t until;
};

static int timed_wait(pthread_cond_t *cond, pthread_mutex_t *mutex, uint64_t left);

static int wait_once(void *opaque)
{
    struct cond_wait *w = opaque;
    if (w->limit == NO_LIMIT) return pthread_cond_wait(w->cond, w->mutex);
    if (w->limit == A_TIME) return pthread_cond_timedwait(w->cond, w->mutex, &w->time);
    uint64_t now = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    return timed_wait(w->cond, w->mutex, w->until > now ? w->until - now : 0);
}

static int cond_wait(struct cond_wait w, uint64_t left)
{
    if (w.limit == SO_LONG) w.until = clock_gettime_nsec_np(CLOCK_UPTIME_RAW) + left;
    return pthread_main_np() ? s32_main_cond_wait(w.cond, w.mutex, wait_once, &w) : wait_once(&w);
}

BRIDGE(b_cond_wait)
{
    pthread_cond_t *cond = guest_cond(A(c, 0));
    pthread_mutex_t *mutex = guest_mutex(A(c, 1));
    if (!cond || !mutex) {
        R32(c, EINVAL);
        return;
    }
    int point = bridge_cancel_point_begin();
    int r = cond_wait((struct cond_wait){.cond = cond, .mutex = mutex}, 0);
    bridge_cancel_point_end(point);
    R32(c, (uint32_t)r);
}

static void cf_epoch_deadline(struct timespec *t)
{
    struct timeval now;
    gettimeofday(&now, NULL);
    long behind = (long)now.tv_sec - (long)t->tv_sec - 978307200L;
    if (behind > -86400 && behind < 86400) t->tv_sec += 978307200L;
}

/* waits until the time that clock says, see sleep.c; a wait that ended too early goes on, with the mutex held in between */
static int timed_wait(pthread_cond_t *cond, pthread_mutex_t *mutex, uint64_t left)
{
    uint64_t now = clock_gettime_nsec_np(CLOCK_UPTIME_RAW), until = now + left;
    for (;;) {
        uint64_t rest = until > now ? until - now : 0, ask = rest < 50000 ? rest : s32_sleep_ask(rest);
        struct timespec t = {(time_t)(ask / 1000000000), (long)(ask % 1000000000)};
        int r = pthread_cond_timedwait_relative_np(cond, mutex, &t);
        if (r != ETIMEDOUT) return r;
        uint64_t then = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
        s32_sleep_took(rest, ask, then - now);
        now = then;
        if (now >= until) return r;
    }
}

BRIDGE(b_cond_timedwait)
{
    struct g_timespec g;
    memcpy(&g, AP(c, 2), sizeof(g));
    struct timespec t = {g.tv_sec, g.tv_nsec};
    if (t.tv_nsec >= 1000000000) {
        t.tv_sec += t.tv_nsec / 1000000000;
        t.tv_nsec %= 1000000000;
    }
    cf_epoch_deadline(&t);
    pthread_cond_t *cond = guest_cond(A(c, 0));
    pthread_mutex_t *mutex = guest_mutex(A(c, 1));
    if (!cond || !mutex) {
        R32(c, EINVAL);
        return;
    }
    int point = bridge_cancel_point_begin();
    struct timespec now;
    clock_gettime(CLOCK_REALTIME, &now);
    int64_t left = t.tv_sec < 0 ? 0 : ((int64_t)t.tv_sec - now.tv_sec) * 1000000000 + t.tv_nsec - now.tv_nsec;
    int r = left > 0 && left < 10000000000 ? cond_wait((struct cond_wait){cond, mutex, SO_LONG, t, 0}, (uint64_t)left)
                                           : cond_wait((struct cond_wait){cond, mutex, A_TIME, t, 0}, 0);
    bridge_cancel_point_end(point);
    R32(c, (uint32_t)r);
}
BRIDGE(b_cond_timedwait_relative)
{
    struct g_timespec g;
    memcpy(&g, AP(c, 2), sizeof(g));
    struct timespec t = {g.tv_sec, g.tv_nsec};
    pthread_cond_t *cond = guest_cond(A(c, 0));
    pthread_mutex_t *mutex = guest_mutex(A(c, 1));
    if (!cond || !mutex) {
        R32(c, EINVAL);
        return;
    }
    int point = bridge_cancel_point_begin();
    int exact = t.tv_sec >= 0 && t.tv_sec < 10 && t.tv_nsec >= 0 && t.tv_nsec < 1000000000 && (t.tv_sec || t.tv_nsec);
    int r = exact ? cond_wait((struct cond_wait){cond, mutex, SO_LONG, t, 0}, (uint64_t)t.tv_sec * 1000000000 + (uint64_t)t.tv_nsec)
                  : pthread_cond_timedwait_relative_np(cond, mutex, &t);
    bridge_cancel_point_end(point);
    R32(c, (uint32_t)r);
}

static uint32_t with_rwlock(struct gcall *c, int (*use)(pthread_rwlock_t *))
{
    pthread_rwlock_t *lock = find_or_create(A(c, 0), KIND_RWLOCK);
    return lock ? (uint32_t)use(lock) : EINVAL;
}

BRIDGE(b_rwlock_init) { reset_object(A(c, 0), KIND_RWLOCK, 0); R32(c, 0); }
BRIDGE(b_rwlock_destroy) { R32(c, (uint32_t)destroy_object(A(c, 0), KIND_RWLOCK)); }
BRIDGE(b_rwlock_rdlock) { R32(c, with_rwlock(c, pthread_rwlock_rdlock)); }
BRIDGE(b_rwlock_wrlock) { R32(c, with_rwlock(c, pthread_rwlock_wrlock)); }
static uint32_t busy(uint32_t r) { return r == EDEADLK ? EBUSY : r; }
BRIDGE(b_rwlock_tryrdlock) { R32(c, busy(with_rwlock(c, pthread_rwlock_tryrdlock))); }
BRIDGE(b_rwlock_trywrlock) { R32(c, busy(with_rwlock(c, pthread_rwlock_trywrlock))); }
BRIDGE(b_rwlock_unlock) { R32(c, with_rwlock(c, pthread_rwlock_unlock)); }

static pthread_mutex_t once_lock = PTHREAD_RECURSIVE_MUTEX_INITIALIZER;

BRIDGE(b_once)
{
    uint32_t control = A(c, 0);
    if (__atomic_load_n((uint32_t *)g2h(control + 4), __ATOMIC_ACQUIRE) == 0x444f4e45) {
        R32(c, 0);
        return;
    }
    s32_lock_for_program(&once_lock);
    if (gr32(control + 4) != 0x444f4e45) {
        cpu_call(A(c, 1), NULL, 0);
        __atomic_store_n((uint32_t *)g2h(control + 4), 0x444f4e45, __ATOMIC_RELEASE);
    }
    s32_unlock(&once_lock);
    R32(c, 0);
}

struct key_slot {
    int used;
    uint32_t destructor;
};

static struct key_slot keys[KEY_COUNT];
static pthread_mutex_t keys_lock = PTHREAD_MUTEX_INITIALIZER;

uint32_t s32_tsd_key_create(uint32_t destructor)
{
    s32_lock(&keys_lock);
    for (uint32_t k = 8; k < KEY_COUNT; ++k) {
        if (!keys[k].used) {
            keys[k].used = 1;
            keys[k].destructor = destructor;
            s32_unlock(&keys_lock);
            return k;
        }
    }
    s32_unlock(&keys_lock);
    return 0;
}

BRIDGE(b_key_create)
{
    uint32_t key = s32_tsd_key_create(A(c, 1));
    if (key) gw32(A(c, 0), key);
    R32(c, key ? 0 : EAGAIN);
}
static uint32_t key_slot(struct gthread *t, uint32_t key) { return t->tsd + s32_tsd_offset() + 4 * key; }

static void clear_key(struct gthread *t, void *context) { gw32(key_slot(t, *(uint32_t *)context), 0); }

static int delete_key(uint32_t k)
{
    s32_lock(&keys_lock);
    int used = k < KEY_COUNT && keys[k].used;
    if (used) {
        keys[k].used = 0;
        s32_signals_with_thread(0, clear_key, &k);
    }
    s32_unlock(&keys_lock);
    return used;
}

BRIDGE(b_key_delete) { R32(c, delete_key(A(c, 0)) ? 0 : EINVAL); }
static uint32_t l_getspecific(const uint32_t *a)
{
    return a[0] < KEY_COUNT ? gr32(key_slot(gthread_attach(), a[0])) : 0;
}
BRIDGE(b_getspecific) { R32(c, l_getspecific(c->args)); }
static uint32_t l_setspecific(const uint32_t *a)
{
    uint32_t k = a[0];
    if (k >= KEY_COUNT || k == 0 || (k >= 8 && !keys[k].used)) return EINVAL;
    gw32(key_slot(gthread_attach(), k), a[1]);
    return 0;
}
BRIDGE(b_setspecific) { R32(c, l_setspecific(c->args)); }

/* A task storage index is a pthread key, and programs mix the two families */
enum { kMPInsufficientResourcesErr = -29298 };

static uint32_t *task_storage(uint32_t k)
{
    return k < KEY_COUNT && keys[k].used ? g2h(key_slot(gthread_attach(), k)) : NULL;
}

static uint32_t l_MPGetTaskStorageValue(const uint32_t *a)
{
    uint32_t *value = task_storage(a[0]);
    return value ? *value : 0;
}

static uint32_t l_MPSetTaskStorageValue(const uint32_t *a)
{
    uint32_t *value = task_storage(a[0]);
    if (!value) return (uint32_t)kMPInsufficientResourcesErr;
    *value = a[1];
    return 0;
}

BRIDGE(b_MPGetTaskStorageValue) { R32(c, l_MPGetTaskStorageValue(c->args)); }
BRIDGE(b_MPSetTaskStorageValue) { R32(c, l_MPSetTaskStorageValue(c->args)); }
BRIDGE(b_MPDeallocateTaskStorageIndex) { R32(c, delete_key(A(c, 0)) ? 0 : (uint32_t)kMPInsufficientResourcesErr); }

BRIDGE(b_MPAllocateTaskStorageIndex)
{
    uint32_t key = A(c, 0) ? s32_tsd_key_create(0) : 0;
    if (key) gw32(A(c, 0), key);
    R32(c, key ? 0 : A(c, 0) ? (uint32_t)kMPInsufficientResourcesErr : (uint32_t)-50);
}

struct tlv_image {
    uint32_t key;
    uint32_t start;
    uint32_t size;
};

static struct tlv_image tlv_images[64];
static unsigned tlv_count;

static void tlv_release(struct gcall *c) { gfree(A(c, 0)); }

uint32_t s32_tlv_register(uint32_t start, uint32_t size)
{
    static uint32_t release;
    if (!release) release = bridge_callback(tlv_release, "tlv_release");
    s32_lock(&keys_lock);
    unsigned n = tlv_count;
    s32_unlock(&keys_lock);
    if (n >= sizeof(tlv_images) / sizeof(tlv_images[0])) return 0;
    uint32_t key = s32_tsd_key_create(release);
    if (!key) return 0;
    s32_lock(&keys_lock);
    tlv_images[tlv_count++] = (struct tlv_image){key, start, size};
    s32_unlock(&keys_lock);
    return key;
}

BRIDGE(b_tlv_address)
{
    uint32_t descriptor = A(c, 0), key = gr32(descriptor + 4);
    struct gthread *t = gthread_attach();
    uint32_t block = key < KEY_COUNT ? gr32(key_slot(t, key)) : 0;
    if (!block) {
        struct tlv_image image = {0, 0, 0};
        s32_lock(&keys_lock);
        for (unsigned k = 0; k < tlv_count; ++k)
            if (tlv_images[k].key == key) image = tlv_images[k];
        s32_unlock(&keys_lock);
        if (!image.key) {
            s32_error("thread-local variable with an unknown key %u", key);
            abort();
        }
        block = gcalloc(1, image.size ? image.size : 1);
        if (image.size) memcpy(g2h(block), g2h(image.start), image.size);
        gw32(key_slot(t, key), block);
    }
    R32(c, block + gr32(descriptor + 8));
}

BRIDGE(b_tlv_bootstrap)
{
    s32_error("a thread-local variable was used before the loader set it up");
    abort();
}

static _Thread_local struct {
    uint32_t (*list)[2];
    size_t count, room;
} tlv_exits;

BRIDGE(b_tlv_atexit)
{
    if (tlv_exits.count == tlv_exits.room) {
        tlv_exits.room = tlv_exits.room ? tlv_exits.room * 2 : 16;
        tlv_exits.list = realloc(tlv_exits.list, tlv_exits.room * sizeof(*tlv_exits.list));
        if (!tlv_exits.list) abort();
    }
    tlv_exits.list[tlv_exits.count][0] = A(c, 0);
    tlv_exits.list[tlv_exits.count++][1] = A(c, 1);
}

void s32_tlv_exit(void)
{
    while (tlv_exits.count) {
        const uint32_t *exit = tlv_exits.list[--tlv_exits.count];
        uint32_t function = exit[0], argument = exit[1];
        cpu_call(function, &argument, 1);
    }
    free(tlv_exits.list);
    tlv_exits.list = NULL;
    tlv_exits.room = 0;
}

static void run_key_destructors(struct gthread *t)
{
    s32_tlv_exit();
    for (int round = 0; round < 4; ++round) {
        int ran = 0;
        for (uint32_t k = 8; k < KEY_COUNT; ++k) {
            if (!keys[k].used || !keys[k].destructor) continue;
            uint32_t value = gr32(key_slot(t, k));
            if (!value) continue;
            gw32(key_slot(t, k), 0);
            cpu_call(keys[k].destructor, &value, 1);
            ran = 1;
        }
        if (!ran) break;
    }
}

struct thread_record {
    uint32_t guest;
    pthread_t host;
    int used;
    int detached;
    int finished;
    int joining;
};

static struct thread_record threads[1024];
static pthread_mutex_t threads_lock = PTHREAD_MUTEX_INITIALIZER;

struct start_context {
    uint32_t (*run)(void *);
    void (*finished)(void *);
    void *opaque;
    uint32_t function;
    uint32_t argument;
    uint32_t caller;
    uint32_t stack_size;
    uint32_t stack_high; /* 0 unless the program brings the stack */
    uint32_t id_at;
    int detached;
    int32_t qos;
    semaphore_t suspended; /* the new thread waits for it until it has been suspended */
    pthread_mutex_t lock;
    pthread_cond_t ready;
    thread_t port;
    int started;
    int on_stack; /* the argument points into the stack of the thread that starts this one */
    int begun;
    int holders;
};

static void register_thread(uint32_t guest, int detached)
{
    s32_lock(&threads_lock);
    for (unsigned k = 0; k < 1024; ++k) {
        if (threads[k].used && threads[k].guest == guest) threads[k].used = 0;
    }
    for (unsigned k = 0; k < 1024; ++k) {
        if (!threads[k].used) {
            threads[k] = (struct thread_record){guest, pthread_self(), 1, detached, 0, 0};
            break;
        }
    }
    s32_unlock(&threads_lock);
}

static int thread_finished(uint32_t guest)
{
    int keep = 0;
    s32_lock(&threads_lock);
    for (unsigned k = 0; k < 1024; ++k) {
        if (!threads[k].used || threads[k].guest != guest) continue;
        if (threads[k].detached) {
            threads[k].used = 0;
        } else {
            __atomic_store_n(&threads[k].finished, 1, __ATOMIC_SEQ_CST);
            if (__atomic_load_n(&s32_main_wants, __ATOMIC_SEQ_CST) == &threads[k]) s32_main_unlocked();
            keep = 1;
        }
        break;
    }
    s32_unlock(&threads_lock);
    return keep;
}

static int running_threads;
void bridge_guest_exit(int status) __attribute__((noreturn));

static void count_running(struct gthread *t, void *count) { *(int *)count += t->depth > 0; }

/* After pthread_exit on the main thread the process ends with its last thread. The runtime's threads do not count, and those that
   macOS makes for NSThread and for queues tell nothing when they come and go. */
static void *wait_for_last(void *unused)
{
    (void)unused;
    enum { LOOKS = 10, PAUSE = 10000 };
    for (int quiet = 0; quiet < LOOKS; ++quiet) {
        int running = 0;
        usleep(PAUSE);
        s32_signals_with_thread(0, count_running, &running);
        if (running || __atomic_load_n(&running_threads, __ATOMIC_SEQ_CST)) quiet = -1;
    }
    bridge_guest_exit(0);
}

static void run_cleanup_handlers(struct gthread *t)
{
    for (int guard = 0; guard < 256; ++guard) {
        uint32_t record = gr32(t->tsd + 4);
        if (!record) break;
        uint32_t routine = gr32(record), argument = gr32(record + 4);
        gw32(t->tsd + 4, gr32(record + 8));
        if (routine) cpu_call(routine, &argument, 1);
    }
}

static __thread void (*body_finished)(void *);
static __thread void *body_opaque;

static void thread_ended(struct gthread *t)
{
    uint32_t guest = t->tsd;
    run_key_destructors(t);
    if (body_finished) body_finished(body_opaque);
    __atomic_sub_fetch(&running_threads, 1, __ATOMIC_SEQ_CST);
    s32_signals_thread_ends(t);
    t->keep_tsd = thread_finished(guest);
    gthread_detach();
}

static void thread_cancelled(void *opaque)
{
    struct gthread *t = opaque;
    pthread_setcancelstate(PTHREAD_CANCEL_DISABLE, NULL);
    run_cleanup_handlers(t);
    thread_ended(t);
}

static void let_go(struct start_context *context)
{
    int last = --context->holders == 0;
    pthread_mutex_unlock(&context->lock);
    if (!last) return;
    pthread_mutex_destroy(&context->lock);
    pthread_cond_destroy(&context->ready);
    free(context);
}

static void thread_begun(void *opaque)
{
    struct start_context *context = opaque;
    pthread_mutex_lock(&context->lock);
    context->begun = 1;
    pthread_cond_signal(&context->ready);
    let_go(context);
}

static void *thread_main(void *opaque)
{
    pthread_setcancelstate(PTHREAD_CANCEL_DISABLE, NULL);
    guest_created = 1;
    __atomic_add_fetch(&running_threads, 1, __ATOMIC_SEQ_CST);
    struct start_context *context = opaque;
    struct gthread *t = context->stack_high ? gthread_attach_on(context->stack_high, context->stack_size) : gthread_attach_sized(context->stack_size);
    uint32_t function = context->function, argument = context->argument;
    t->start_function = function;
    t->start_argument = argument;
    t->start_caller = context->caller;
    uint32_t (*run)(void *) = context->run;
    body_finished = context->finished;
    body_opaque = context->opaque;
    register_thread(t->tsd, context->detached);
    semaphore_t suspended = context->suspended;
    pthread_mutex_lock(&context->lock);
    if (context->id_at) gw32(context->id_at, t->tsd);
    if (context->on_stack) {
        t->begun = thread_begun;
        t->begun_context = context;
        ++context->holders;
        context->port = pthread_mach_thread_np(pthread_self());
    }
    context->started = 1;
    pthread_cond_signal(&context->ready);
    pthread_mutex_unlock(&context->lock);
    if (suspended) {
        while (semaphore_wait(suspended) == KERN_ABORTED) {}
        semaphore_destroy(mach_task_self(), suspended);
    }
    uint32_t result;
    pthread_cleanup_push(thread_cancelled, t);
    result = run ? run(body_opaque) : (uint32_t)cpu_call(function, &argument, 1);
    pthread_cleanup_pop(0);
    cpu_begun(t);
    thread_ended(t);
    return (void *)(uintptr_t)result;
}

#ifdef __x86_64__
/* How long the processor has run a thread, in microseconds */
static int64_t thread_ran(thread_t thread)
{
    struct thread_basic_info info;
    mach_msg_type_number_t count = THREAD_BASIC_INFO_COUNT;
    if (thread_info(thread, THREAD_BASIC_INFO, (thread_info_t)&info, &count) != KERN_SUCCESS) return INT64_MAX;
    return (info.user_time.seconds + info.system_time.seconds) * (int64_t)USEC_PER_SEC + info.user_time.microseconds +
           info.system_time.microseconds;
}
#endif

/* A thread that gets the address of a local variable must read it before that function returns. On a Mac of the time it
   does: it runs a few microseconds after pthread_create, and nobody translates its code first. An Intel processor runs the
   code itself and tells nothing until the first call of a function of macOS, so there it has begun once it ran for a while. */
static void wait_for_begin(struct start_context *context)
{
    enum { LONGEST = 3000000, LOOK = 100000, ENOUGH = 500 };
#ifdef __x86_64__
    int64_t ran = -1;
#endif
    uint64_t until = clock_gettime_nsec_np(CLOCK_UPTIME_RAW) + LONGEST;
    pthread_mutex_lock(&context->lock);
    while (!context->begun && clock_gettime_nsec_np(CLOCK_UPTIME_RAW) < until) {
#ifdef __x86_64__
        int64_t now = thread_ran(context->port);
        if (ran < 0) ran = now;
        if (now - ran >= ENOUGH || now == INT64_MAX) break;
#endif
        struct timespec rest = {0, LOOK};
        pthread_cond_timedwait_relative_np(&context->ready, &context->lock, &rest);
    }
    let_go(context);
}

/* begins: what wait_for_begin wants if this thread has to wait, else NULL */
static int start_thread(struct start_context *context, pthread_t *host, struct start_context **begins)
{
    *begins = NULL;
    s32_host_before_threads();
    context->holders = 1;
    pthread_mutex_init(&context->lock, NULL);
    pthread_cond_init(&context->ready, NULL);
    pthread_attr_t host_attr;
    pthread_attr_init(&host_attr);
    /* Java's code runs on the host's stack, with frames up to twice as large */
    size_t host_stack = round_page(2 * (size_t)context->stack_size);
    pthread_attr_setstacksize(&host_attr, host_stack > 1 << 20 ? host_stack : 1 << 20);
    if (context->detached) pthread_attr_setdetachstate(&host_attr, PTHREAD_CREATE_DETACHED);
    if (context->qos & 0xff) pthread_attr_set_qos_class_np(&host_attr, context->qos & 0xff, context->qos >> 8);
    int r = pthread_create(host, &host_attr, thread_main, context);
    pthread_attr_destroy(&host_attr);
    if (!r) {
        pthread_mutex_lock(&context->lock);
        while (!context->started) pthread_cond_wait(&context->ready, &context->lock);
        if (context->suspended) {
            thread_suspend(pthread_mach_thread_np(*host));
            semaphore_signal(context->suspended);
        } else if (context->on_stack) {
            *begins = context;
            pthread_mutex_unlock(&context->lock);
            return 0;
        }
    } else {
        if (context->suspended) semaphore_destroy(mach_task_self(), context->suspended);
        pthread_mutex_lock(&context->lock);
    }
    let_go(context);
    return r;
}

static int on_this_stack(uint32_t address)
{
    struct gthread *t = gthread_attach();
    return address > t->sp && address < t->stack_high;
}

static void create_thread(struct gcall *c, int suspended);

BRIDGE(b_create) { create_thread(c, 0); }
BRIDGE(b_create_suspended) { create_thread(c, 1); }

static void create_thread(struct gcall *c, int suspended)
{
    uint32_t attr = A(c, 1);
    uint32_t stack_size = 512 * 1024;
    int detached = 0;
    if (attr && gr32(attr) != ATTR_SIG) {
        R32(c, EINVAL);
        return;
    }
    if (attr) {
        detached = gr32(attr + 4) == PTHREAD_CREATE_DETACHED;
        if (gr32(attr + 8)) stack_size = gr32(attr + 8);
    }
    struct start_context *context = calloc(1, sizeof(*context));
    context->function = A(c, 2);
    context->argument = A(c, 3);
    context->caller = c->ret;
    context->stack_size = stack_size;
    if (attr) context->stack_high = gr32(attr + ATTR_STACKADDR);
    context->detached = detached;
    if (attr) context->qos = (int32_t)gr32(attr + ATTR_QOS);
    if (suspended && semaphore_create(mach_task_self(), &context->suspended, SYNC_POLICY_FIFO, 0) != KERN_SUCCESS) {
        free(context);
        R32(c, EAGAIN);
        return;
    }
    context->id_at = A(c, 0);
    context->on_stack = !suspended && on_this_stack(context->argument);
    pthread_t host;
    struct start_context *begins;
    R32(c, (uint32_t)start_thread(context, &host, &begins));
    if (begins) wait_for_begin(begins);
}

int s32_thread_start(uint32_t (*run)(void *), void (*finished)(void *), void *opaque, uint32_t argument, uint32_t stack_size,
                     pthread_t *out, void **begins)
{
    struct start_context *wait;
    struct start_context *context = calloc(1, sizeof(*context));
    context->run = run;
    context->finished = finished;
    context->opaque = opaque;
    context->stack_size = stack_size;
    context->detached = 1;
    context->on_stack = on_this_stack(argument);
    int r = start_thread(context, out, &wait);
    *begins = wait;
    return r;
}

void s32_thread_let_begin(void *begins)
{
    if (begins) wait_for_begin(begins);
}

static struct thread_record *find_thread(uint32_t guest)
{
    for (unsigned k = 0; k < 1024; ++k) {
        if (threads[k].used && threads[k].guest == guest) return &threads[k];
    }
    return NULL;
}

static int host_thread(uint32_t guest, pthread_t *out, int forget)
{
    s32_lock(&threads_lock);
    struct thread_record *r = find_thread(guest);
    if (r) {
        *out = r->host;
        if (forget) r->used = 0;
    }
    s32_unlock(&threads_lock);
    return r != NULL;
}

static int has_ended(void *opaque)
{
    struct thread_record *r = opaque;
    return __atomic_load_n(&r->finished, __ATOMIC_SEQ_CST) || pthread_kill(r->host, 0) == ESRCH;
}

BRIDGE(b_join)
{
    uint32_t guest = A(c, 0);
    s32_lock(&threads_lock);
    struct thread_record *record = find_thread(guest);
    int state = !record ? ESRCH : record->detached || record->joining ? EINVAL : 0;
    pthread_t host = record ? record->host : NULL;
    if (!state) record->joining = 1;
    s32_unlock(&threads_lock);
    if (state) {
        R32(c, (uint32_t)state);
        return;
    }
    if (pthread_equal(host, pthread_self())) {
        s32_lock(&threads_lock);
        record->joining = 0;
        s32_unlock(&threads_lock);
        R32(c, EDEADLK);
        return;
    }
    void *value = NULL;
    int point = bridge_cancel_point_begin();
    if (pthread_main_np()) s32_main_until(record, 10, has_ended, record);
    int r = pthread_join(host, &value);
    bridge_cancel_point_end(point);
    s32_lock(&threads_lock);
    if (r) record->joining = 0;
    else record->used = 0;
    s32_unlock(&threads_lock);
    if (!r) gfree(guest);
    if (!r && A(c, 1)) gw32(A(c, 1), (uint32_t)(uintptr_t)value);
    R32(c, (uint32_t)r);
}
BRIDGE(b_detach)
{
    uint32_t guest = A(c, 0);
    s32_lock(&threads_lock);
    struct thread_record *record = find_thread(guest);
    int state = !record ? ESRCH : record->detached || record->joining ? EINVAL : 0;
    pthread_t host = record ? record->host : NULL;
    int finished = record && !state && record->finished;
    if (!state) {
        if (finished) record->used = 0;
        else record->detached = 1;
    }
    s32_unlock(&threads_lock);
    if (state) {
        R32(c, (uint32_t)state);
        return;
    }
    if (finished) gfree(guest);
    R32(c, (uint32_t)pthread_detach(host));
}
static uint32_t l_self(const uint32_t *a) { return gthread_attach()->tsd; }
BRIDGE(b_self) { R32(c, l_self(c->args)); }
static uint32_t l_equal(const uint32_t *a) { return a[0] == a[1]; }
BRIDGE(b_equal) { R32(c, l_equal(c->args)); }
BRIDGE(b_exit)
{
    void *result = (void *)(uintptr_t)A(c, 0);
    if (guest_created) pthread_exit(result);
    struct gthread *t = gthread_attach();
    uint32_t guest = t->tsd;
    run_cleanup_handlers(t);
    run_key_destructors(t);
    int main = pthread_main_np();
    s32_signals_thread_ends(t);
    t->keep_tsd = thread_finished(guest);
    gthread_detach();
    pthread_t last;
    if (main && pthread_create(&last, NULL, wait_for_last, NULL)) bridge_guest_exit(0);
    pthread_exit(result);
}

BRIDGE(b_thread_resume) { R32(c, (uint32_t)thread_resume(A(c, 0))); }

BRIDGE(b_thread_suspend)
{
    mach_port_t port = A(c, 0);
    int other = port != pthread_mach_thread_np(pthread_self());
    if (other) gmem_hold();
    kern_return_t r = thread_suspend(port);
    if (other) gmem_let_go();
    R32(c, (uint32_t)r);
}

/* macOS no longer ends the threads of another program, and takes the port away with its refusal. Such a thread stops for
   good instead, outside of the kernel's waits, so that it takes no lock any more. It gets a moment to come to a wait
   first, where it holds the fewest. */
static kern_return_t stop_elsewhere(mach_port_t thread)
{
    for (int k = 0; k < 40; ++k) {
        thread_basic_info_data_t info;
        mach_msg_type_number_t count = THREAD_BASIC_INFO_COUNT;
        if (thread_info(thread, THREAD_BASIC_INFO, (thread_info_t)&info, &count) || info.run_state != TH_STATE_RUNNING) break;
        usleep(250);
    }
    kern_return_t r = thread_suspend(thread);
    return r ? r : thread_abort(thread);
}

BRIDGE(b_thread_terminate)
{
    mach_port_t port = A(c, 0);
    if (port == pthread_mach_thread_np(pthread_self())) {
        if (guest_created) pthread_exit(NULL);
        gthread_detach();
        pthread_exit(NULL);
    }
    mach_port_urefs_t before = 0, after = 0;
    int kept = !mach_port_get_refs(mach_task_self(), port, MACH_PORT_RIGHT_SEND, &before) &&
               !mach_port_mod_refs(mach_task_self(), port, MACH_PORT_RIGHT_SEND, 1);
    kern_return_t r = thread_terminate(port);
    if (r == KERN_DENIED && kept) r = stop_elsewhere(port);
    if (kept && !mach_port_get_refs(mach_task_self(), port, MACH_PORT_RIGHT_SEND, &after)) {
        if (after > before) mach_port_mod_refs(mach_task_self(), port, MACH_PORT_RIGHT_SEND, -1);
    } else if (kept) {
        mach_port_mod_refs(mach_task_self(), port, MACH_PORT_RIGHT_DEAD_NAME, -1);
    }
    R32(c, (uint32_t)r);
}

BRIDGE(b_cancel)
{
    pthread_t host;
    if (!host_thread(A(c, 0), &host, 0)) {
        R32(c, ESRCH);
        return;
    }
    R32(c, (uint32_t)pthread_cancel(host));
}

enum { GUEST_CANCEL_ENABLE = 1, GUEST_CANCEL_DISABLE = 0, GUEST_CANCEL_DEFERRED = 2, GUEST_CANCEL_ASYNC = 0 };

BRIDGE(b_setcancelstate)
{
    uint32_t state = A(c, 0);
    if (state != GUEST_CANCEL_ENABLE && state != GUEST_CANCEL_DISABLE) {
        R32(c, EINVAL);
        return;
    }
    if (A(c, 1)) gw32(A(c, 1), guest_cancel_disabled ? GUEST_CANCEL_DISABLE : GUEST_CANCEL_ENABLE);
    guest_cancel_disabled = state == GUEST_CANCEL_DISABLE;
    R32(c, 0);
}

BRIDGE(b_setcanceltype)
{
    uint32_t type = A(c, 0);
    if (type != GUEST_CANCEL_DEFERRED && type != GUEST_CANCEL_ASYNC) {
        R32(c, EINVAL);
        return;
    }
    if (A(c, 1)) gw32(A(c, 1), guest_cancel_async ? GUEST_CANCEL_ASYNC : GUEST_CANCEL_DEFERRED);
    guest_cancel_async = type == GUEST_CANCEL_ASYNC;
    R32(c, 0);
}

BRIDGE(b_testcancel)
{
    int point = bridge_cancel_point_begin();
    pthread_testcancel();
    bridge_cancel_point_end(point);
}
BRIDGE(b_main_np) { R32(c, (uint32_t)pthread_main_np()); }
BRIDGE(b_mach_thread_np)
{
    pthread_t host;
    if (A(c, 0) == gthread_attach()->tsd) {
        R32(c, pthread_mach_thread_np(pthread_self()));
        return;
    }
    R32(c, host_thread(A(c, 0), &host, 0) ? pthread_mach_thread_np(host) : 0);
}
BRIDGE(b_setname_np) { R32(c, (uint32_t)pthread_setname_np(AS(c, 0))); }
BRIDGE(b_threadid_np)
{
    uint64_t id = 0;
    pthread_t host = pthread_self();
    if (A(c, 0) && A(c, 0) != gthread_attach()->tsd) host_thread(A(c, 0), &host, 0);
    int r = pthread_threadid_np(host, &id);
    if (A(c, 1)) gw64(A(c, 1), id);
    R32(c, (uint32_t)r);
}
static void copy_thread(struct gthread *t, void *context) { *(struct gthread *)context = *t; }

BRIDGE(b_get_stacksize_np)
{
    struct gthread t = {0};
    s32_signals_with_thread(A(c, 0), copy_thread, &t);
    R32(c, t.stack_high - t.stack_low);
}
BRIDGE(b_get_stackaddr_np)
{
    struct gthread t = {0};
    s32_signals_with_thread(A(c, 0), copy_thread, &t);
    R32(c, t.stack_high);
}
enum {
    ATTR_GUARD = 12,
    ATTR_INHERIT = 20,
    ATTR_POLICY = 24,
    ATTR_PRIORITY = 28,
    ATTR_SCOPE = 32,
    MUTEXATTR_PROTOCOL = 8,
    MUTEXATTR_PSHARED = 9,
    MUTEXATTR_CEILING = 10,
    CONDATTR_SIG = 0x434e4441,
    RWLOCKATTR_SIG = 0x52574c41,
};

BRIDGE(b_attr_init)
{
    gw32(A(c, 0), ATTR_SIG);
    gw32(A(c, 0) + 4, PTHREAD_CREATE_JOINABLE);
    gw32(A(c, 0) + 8, 512 * 1024);
    gw32(A(c, 0) + ATTR_GUARD, 4096);
    gw32(A(c, 0) + ATTR_STACKADDR, 0);
    gw32(A(c, 0) + ATTR_INHERIT, PTHREAD_INHERIT_SCHED);
    gw32(A(c, 0) + ATTR_POLICY, SCHED_OTHER);
    gw32(A(c, 0) + ATTR_PRIORITY, 31);
    gw32(A(c, 0) + ATTR_SCOPE, PTHREAD_SCOPE_SYSTEM);
    gw32(A(c, 0) + ATTR_QOS, 0);
    R32(c, 0);
}

static int attr_ok(struct gcall *c)
{
    if (A(c, 0) && gr32(A(c, 0)) == ATTR_SIG) return 1;
    R32(c, EINVAL);
    return 0;
}

static void attr_get(struct gcall *c, uint32_t offset)
{
    if (!attr_ok(c)) return;
    if (A(c, 1)) gw32(A(c, 1), gr32(A(c, 0) + offset));
    R32(c, 0);
}

static void attr_set(struct gcall *c, uint32_t offset, uint32_t low, uint32_t high)
{
    if (!attr_ok(c)) return;
    if (A(c, 1) < low || A(c, 1) > high) {
        R32(c, EINVAL);
        return;
    }
    gw32(A(c, 0) + offset, A(c, 1));
    R32(c, 0);
}

BRIDGE(b_attr_getguardsize) { attr_get(c, ATTR_GUARD); }
BRIDGE(b_attr_setguardsize)
{
    if (!attr_ok(c)) return;
    if (A(c, 1) & 0xfff) {
        R32(c, EINVAL);
        return;
    }
    gw32(A(c, 0) + ATTR_GUARD, A(c, 1));
    R32(c, 0);
}
BRIDGE(b_attr_getinheritsched) { attr_get(c, ATTR_INHERIT); }
BRIDGE(b_attr_setinheritsched) { attr_set(c, ATTR_INHERIT, PTHREAD_INHERIT_SCHED, PTHREAD_EXPLICIT_SCHED); }
BRIDGE(b_attr_getschedpolicy) { attr_get(c, ATTR_POLICY); }
BRIDGE(b_attr_setschedpolicy)
{
    if (attr_ok(c) && A(c, 1) == SCHED_FIFO) {
        gw32(A(c, 0) + ATTR_POLICY, SCHED_FIFO);
        R32(c, 0);
        return;
    }
    attr_set(c, ATTR_POLICY, SCHED_OTHER, SCHED_RR);
}
BRIDGE(b_attr_getscope) { attr_get(c, ATTR_SCOPE); }
BRIDGE(b_attr_setscope)
{
    if (attr_ok(c) && A(c, 1) == PTHREAD_SCOPE_PROCESS) {
        R32(c, ENOTSUP);
        return;
    }
    attr_set(c, ATTR_SCOPE, PTHREAD_SCOPE_SYSTEM, PTHREAD_SCOPE_SYSTEM);
}
BRIDGE(b_attr_getschedparam)
{
    if (!attr_ok(c)) return;
    if (A(c, 1)) {
        gw32(A(c, 1), gr32(A(c, 0) + ATTR_PRIORITY));
        gw32(A(c, 1) + 4, 0);
    }
    R32(c, 0);
}
BRIDGE(b_attr_setschedparam)
{
    if (!attr_ok(c)) return;
    if (A(c, 1)) gw32(A(c, 0) + ATTR_PRIORITY, gr32(A(c, 1)));
    R32(c, 0);
}
BRIDGE(b_attr_getstackaddr) { attr_get(c, ATTR_STACKADDR); }
BRIDGE(b_attr_setstackaddr)
{
    if (!attr_ok(c)) return;
    gw32(A(c, 0) + ATTR_STACKADDR, A(c, 1));
    R32(c, 0);
}
BRIDGE(b_attr_getstack)
{
    if (!attr_ok(c)) return;
    uint32_t size = gr32(A(c, 0) + 8), top = gr32(A(c, 0) + ATTR_STACKADDR);
    if (A(c, 1)) gw32(A(c, 1), top ? top - size : 0);
    if (A(c, 2)) gw32(A(c, 2), size);
    R32(c, 0);
}
BRIDGE(b_attr_setstack)
{
    if (!attr_ok(c)) return;
    if (A(c, 2) < 8192 || (A(c, 1) & 0xfff) || (A(c, 2) & 0xfff)) {
        R32(c, EINVAL);
        return;
    }
    gw32(A(c, 0) + ATTR_STACKADDR, A(c, 1) + A(c, 2));
    gw32(A(c, 0) + 8, A(c, 2));
    R32(c, 0);
}

BRIDGE(b_mutexattr_getpshared)
{
    if (!mutexattr_ok(c)) return;
    uint8_t v = gr8(A(c, 0) + MUTEXATTR_PSHARED);
    if (A(c, 1)) gw32(A(c, 1), v ? v : PTHREAD_PROCESS_PRIVATE);
    R32(c, 0);
}
BRIDGE(b_mutexattr_setpshared)
{
    if (!mutexattr_ok(c)) return;
    if (A(c, 1) != PTHREAD_PROCESS_PRIVATE && A(c, 1) != PTHREAD_PROCESS_SHARED) {
        R32(c, EINVAL);
        return;
    }
    gw8(A(c, 0) + MUTEXATTR_PSHARED, (uint8_t)A(c, 1));
    R32(c, 0);
}
BRIDGE(b_mutexattr_getprotocol)
{
    if (!mutexattr_ok(c)) return;
    if (A(c, 1)) gw32(A(c, 1), gr8(A(c, 0) + MUTEXATTR_PROTOCOL));
    R32(c, 0);
}
BRIDGE(b_mutexattr_setprotocol)
{
    if (!mutexattr_ok(c)) return;
    if (A(c, 1) > PTHREAD_PRIO_PROTECT) {
        R32(c, EINVAL);
        return;
    }
    gw8(A(c, 0) + MUTEXATTR_PROTOCOL, (uint8_t)A(c, 1));
    R32(c, 0);
}
/* 1 is fair share, 3 is first fit */
BRIDGE(b_mutexattr_getpolicy)
{
    if (!mutexattr_ok(c)) return;
    if (A(c, 1)) gw32(A(c, 1), gr8(A(c, 0) + MUTEXATTR_POLICY) ? gr8(A(c, 0) + MUTEXATTR_POLICY) : 1);
    R32(c, 0);
}
BRIDGE(b_mutexattr_setpolicy)
{
    if (!mutexattr_ok(c)) return;
    if (A(c, 1) != 1 && A(c, 1) != 3) {
        R32(c, EINVAL);
        return;
    }
    gw8(A(c, 0) + MUTEXATTR_POLICY, (uint8_t)A(c, 1));
    R32(c, 0);
}
BRIDGE(b_attr_set_qos_class)
{
    if (!attr_ok(c)) return;
    pthread_attr_t probe;
    pthread_attr_init(&probe);
    const int r = pthread_attr_set_qos_class_np(&probe, A(c, 1), (int)A(c, 2));
    qos_class_t class = QOS_CLASS_UNSPECIFIED;
    int relative = 0;
    pthread_attr_get_qos_class_np(&probe, &class, &relative);
    pthread_attr_destroy(&probe);
    if (!r) gw32(A(c, 0) + ATTR_QOS, (class & 0xff) | (uint32_t)relative << 8);
    R32(c, (uint32_t)r);
}
BRIDGE(b_attr_get_qos_class)
{
    if (!attr_ok(c)) return;
    const int32_t both = (int32_t)gr32(A(c, 0) + ATTR_QOS);
    if (A(c, 1)) gw32(A(c, 1), (uint32_t)both & 0xff);
    if (A(c, 2)) gw32(A(c, 2), (uint32_t)(both >> 8));
    R32(c, 0);
}
BRIDGE(b_get_qos_class)
{
    pthread_t host = A(c, 0) == gthread_attach()->tsd ? pthread_self() : NULL;
    if (!host) host_thread(A(c, 0), &host, 0);
    R32(c, host ? (uint32_t)pthread_get_qos_class_np(host, A(c, 1) ? AP(c, 1) : NULL, A(c, 2) ? AP(c, 2) : NULL) : ESRCH);
}
BRIDGE(b_override_qos_class_start)
{
    pthread_t host = A(c, 0) == gthread_attach()->tsd ? pthread_self() : NULL;
    if (!host) host_thread(A(c, 0), &host, 0);
    R32(c, host ? handle_for_opaque(pthread_override_qos_class_start_np(host, A(c, 1), (int)A(c, 2))) : 0);
}
BRIDGE(b_override_qos_class_end)
{
    pthread_override_t override = handle_host(A(c, 0));
    if (override) handle_drop(A(c, 0));
    R32(c, override ? (uint32_t)pthread_override_qos_class_end_np(override) : EINVAL);
}
BRIDGE(b_mutexattr_getprioceiling)
{
    if (!mutexattr_ok(c)) return;
    if (A(c, 1)) gw32(A(c, 1), (uint32_t)(int32_t)(int16_t)gr16(A(c, 0) + MUTEXATTR_CEILING));
    R32(c, 0);
}
BRIDGE(b_mutexattr_setprioceiling)
{
    if (!mutexattr_ok(c)) return;
    gw16(A(c, 0) + MUTEXATTR_CEILING, (uint16_t)A(c, 1));
    R32(c, 0);
}
BRIDGE(b_mutex_getprioceiling)
{
    int ceiling = 0;
    pthread_mutex_t *m = guest_mutex(A(c, 0));
    int r = m ? pthread_mutex_getprioceiling(m, &ceiling) : EINVAL;
    if (!r && A(c, 1)) gw32(A(c, 1), (uint32_t)ceiling);
    R32(c, (uint32_t)r);
}
BRIDGE(b_mutex_setprioceiling)
{
    int old = 0;
    pthread_mutex_t *m = guest_mutex(A(c, 0));
    int r = m ? pthread_mutex_setprioceiling(m, (int)A(c, 1), &old) : EINVAL;
    if (!r && A(c, 2)) gw32(A(c, 2), (uint32_t)old);
    R32(c, (uint32_t)r);
}

BRIDGE(b_condattr_init) { gw32(A(c, 0), CONDATTR_SIG); gw32(A(c, 0) + 4, PTHREAD_PROCESS_PRIVATE); R32(c, 0); }
BRIDGE(b_condattr_getpshared)
{
    uint32_t v = A(c, 0) && gr32(A(c, 0)) == CONDATTR_SIG ? gr32(A(c, 0) + 4) : PTHREAD_PROCESS_PRIVATE;
    if (A(c, 1)) gw32(A(c, 1), v);
    R32(c, 0);
}
BRIDGE(b_condattr_setpshared)
{
    if (A(c, 1) != PTHREAD_PROCESS_PRIVATE && A(c, 1) != PTHREAD_PROCESS_SHARED) {
        R32(c, EINVAL);
        return;
    }
    if (A(c, 0) && gr32(A(c, 0)) == CONDATTR_SIG) gw32(A(c, 0) + 4, A(c, 1));
    R32(c, 0);
}

BRIDGE(b_rwlockattr_init) { gw32(A(c, 0), RWLOCKATTR_SIG); gw32(A(c, 0) + 4, PTHREAD_PROCESS_PRIVATE); R32(c, 0); }
BRIDGE(b_rwlockattr_destroy) { gw32(A(c, 0), 0); R32(c, 0); }
BRIDGE(b_rwlockattr_getpshared)
{
    if (!A(c, 0) || gr32(A(c, 0)) != RWLOCKATTR_SIG) {
        R32(c, EINVAL);
        return;
    }
    if (A(c, 1)) gw32(A(c, 1), gr32(A(c, 0) + 4));
    R32(c, 0);
}
BRIDGE(b_rwlockattr_setpshared)
{
    if (!A(c, 0) || gr32(A(c, 0)) != RWLOCKATTR_SIG ||
        (A(c, 1) != PTHREAD_PROCESS_PRIVATE && A(c, 1) != PTHREAD_PROCESS_SHARED)) {
        R32(c, EINVAL);
        return;
    }
    gw32(A(c, 0) + 4, A(c, 1));
    R32(c, 0);
}

static int concurrency;

BRIDGE(b_getconcurrency) { R32(c, (uint32_t)concurrency); }
BRIDGE(b_setconcurrency)
{
    if ((int32_t)A(c, 0) < 0) {
        R32(c, EINVAL);
        return;
    }
    concurrency = (int)A(c, 0);
    R32(c, 0);
}
BRIDGE(b_yield_np) { (void)c; sched_yield(); }
BRIDGE(b_is_threaded_np) { R32(c, (uint32_t)pthread_is_threaded_np()); }

static int any_host_thread(uint32_t guest, pthread_t *out)
{
    if (guest == gthread_attach()->tsd) {
        *out = pthread_self();
        return 1;
    }
    if (host_thread(guest, out, 0)) return 1;
    uintptr_t host = s32_signals_host_thread(guest);
    if (!host) return 0;
    *out = (pthread_t)host;
    return 1;
}

BRIDGE(b_getname_np)
{
    pthread_t host;
    if (!any_host_thread(A(c, 0), &host)) {
        R32(c, ESRCH);
        return;
    }
    R32(c, (uint32_t)pthread_getname_np(host, AP(c, 1), A(c, 2)));
}

BRIDGE(b_from_mach_thread_np)
{
    if ((mach_port_t)A(c, 0) == pthread_mach_thread_np(pthread_self())) {
        R32(c, gthread_attach()->tsd);
        return;
    }
    R32(c, s32_signals_guest_for_port(A(c, 0)));
}

BRIDGE(b_cond_signal_thread_np)
{
    pthread_t host = NULL;
    if (A(c, 1) && !any_host_thread(A(c, 1), &host)) {
        R32(c, ESRCH);
        return;
    }
    pthread_cond_t *cond = guest_cond(A(c, 0));
    if (cond) s32_main_cond_signal(cond);
    R32(c, cond ? (uint32_t)pthread_cond_signal_thread_np(cond, host) : EINVAL);
}

BRIDGE(b_getugid_np)
{
    guest_set_errno(ESRCH);
    R32(c, (uint32_t)-1);
}

BRIDGE(b_setugid_np)
{
    guest_set_errno(EPERM);
    R32(c, (uint32_t)-1);
}

struct fork_hook {
    uint32_t prepare, parent, child;
};

static struct fork_hook fork_hooks[64];
static int fork_hook_count;

static void run_fork_hooks(int which)
{
    if (!gthread_current()) return;
    if (which == 0) {
        for (int k = fork_hook_count - 1; k >= 0; --k)
            if (fork_hooks[k].prepare) cpu_call(fork_hooks[k].prepare, NULL, 0);
        return;
    }
    for (int k = 0; k < fork_hook_count; ++k) {
        uint32_t fn = which == 1 ? fork_hooks[k].parent : fork_hooks[k].child;
        if (fn) cpu_call(fn, NULL, 0);
    }
}

static void fork_prepare(void) { run_fork_hooks(0); }
static void fork_parent(void) { run_fork_hooks(1); }
static void fork_child(void) { run_fork_hooks(2); }

BRIDGE(b_atfork)
{
    static int registered;
    if (fork_hook_count >= 64) {
        R32(c, ENOMEM);
        return;
    }
    if (!registered) {
        registered = 1;
        pthread_atfork(fork_prepare, fork_parent, fork_child);
    }
    fork_hooks[fork_hook_count++] = (struct fork_hook){A(c, 0), A(c, 1), A(c, 2)};
    R32(c, 0);
}
BRIDGE(b_attr_destroy)
{
    if (!attr_ok(c)) return;
    gw32(A(c, 0), 0);
    R32(c, 0);
}
BRIDGE(b_attr_setdetachstate) { attr_set(c, 4, PTHREAD_CREATE_JOINABLE, PTHREAD_CREATE_DETACHED); }
BRIDGE(b_attr_getdetachstate) { attr_get(c, 4); }
BRIDGE(b_attr_setstacksize)
{
    if (!attr_ok(c)) return;
    if (A(c, 1) < 8192 || (A(c, 1) & 0xfff)) {
        R32(c, EINVAL);
        return;
    }
    gw32(A(c, 0) + 8, A(c, 1));
    R32(c, 0);
}
BRIDGE(b_attr_getstacksize) { attr_get(c, 8); }
BRIDGE(b_sched_yield) { R32(c, (uint32_t)sched_yield()); }
static void set_sched(struct gthread *t, void *context)
{
    const int *value = context;
    t->sched_policy = value[0];
    t->sched_priority = value[1];
}
BRIDGE(b_getschedparam)
{
    struct gthread t = {0};
    if (!s32_signals_with_thread(A(c, 0), copy_thread, &t)) {
        R32(c, ESRCH);
        return;
    }
    gw32(A(c, 1), t.sched_policy ? (uint32_t)t.sched_policy : SCHED_OTHER);
    gw32(A(c, 2), t.sched_policy ? (uint32_t)t.sched_priority : 31);
    R32(c, 0);
}
BRIDGE(b_setschedparam)
{
    int value[2] = {(int)A(c, 1), (int)gr32(A(c, 2))};
    if (value[0] != SCHED_OTHER && value[0] != SCHED_RR && value[0] != SCHED_FIFO) R32(c, EINVAL);
    else R32(c, s32_signals_with_thread(A(c, 0), set_sched, value) ? 0 : ESRCH);
}

static uint32_t *atomic32(struct gcall *c, unsigned index)
{
    return (uint32_t *)g2h(A(c, index));
}

static uint32_t l_atomic_add32(const uint32_t *a) { return __atomic_add_fetch((uint32_t *)g2h(a[1]), a[0], __ATOMIC_SEQ_CST); }
static uint32_t l_atomic_increment32(const uint32_t *a) { return __atomic_add_fetch((uint32_t *)g2h(a[0]), 1, __ATOMIC_SEQ_CST); }
static uint32_t l_atomic_decrement32(const uint32_t *a) { return __atomic_sub_fetch((uint32_t *)g2h(a[0]), 1, __ATOMIC_SEQ_CST); }
static uint32_t l_atomic_cas32(const uint32_t *a)
{
    uint32_t expected = a[0];
    return __atomic_compare_exchange_n((uint32_t *)g2h(a[2]), &expected, a[1], 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
}
static uint32_t l_memory_barrier(const uint32_t *a)
{
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    return 0;
}
static uint32_t l_spin_lock_try(const uint32_t *a)
{
    uint32_t expected = 0;
    return __atomic_compare_exchange_n((uint32_t *)g2h(a[0]), &expected, 1, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
}
static uint32_t l_spin_lock_unlock(const uint32_t *a)
{
    __atomic_store_n((uint32_t *)g2h(a[0]), 0, __ATOMIC_RELEASE);
    return 0;
}

BRIDGE(b_atomic_add32) { R32(c, l_atomic_add32(c->args)); }
BRIDGE(b_atomic_increment32) { R32(c, l_atomic_increment32(c->args)); }
BRIDGE(b_atomic_decrement32) { R32(c, l_atomic_decrement32(c->args)); }
BRIDGE(b_atomic_or32) { R32(c, __atomic_or_fetch(atomic32(c, 1), A(c, 0), __ATOMIC_SEQ_CST)); }
BRIDGE(b_atomic_and32) { R32(c, __atomic_and_fetch(atomic32(c, 1), A(c, 0), __ATOMIC_SEQ_CST)); }
BRIDGE(b_atomic_xor32) { R32(c, __atomic_xor_fetch(atomic32(c, 1), A(c, 0), __ATOMIC_SEQ_CST)); }
BRIDGE(b_atomic_or32_orig) { R32(c, __atomic_fetch_or(atomic32(c, 1), A(c, 0), __ATOMIC_SEQ_CST)); }
BRIDGE(b_atomic_and32_orig) { R32(c, __atomic_fetch_and(atomic32(c, 1), A(c, 0), __ATOMIC_SEQ_CST)); }
BRIDGE(b_atomic_xor32_orig) { R32(c, __atomic_fetch_xor(atomic32(c, 1), A(c, 0), __ATOMIC_SEQ_CST)); }
BRIDGE(b_atomic_cas32) { R32(c, l_atomic_cas32(c->args)); }
BRIDGE(b_atomic_add64)
{
    uint64_t *p = (uint64_t *)g2h(A(c, 2));
    R64(c, __atomic_add_fetch(p, (uint64_t)AQ(c, 0), __ATOMIC_SEQ_CST));
}
BRIDGE(b_atomic_increment64)
{
    uint64_t *p = (uint64_t *)g2h(A(c, 0));
    R64(c, __atomic_add_fetch(p, 1, __ATOMIC_SEQ_CST));
}
BRIDGE(b_atomic_decrement64)
{
    uint64_t *p = (uint64_t *)g2h(A(c, 0));
    R64(c, __atomic_sub_fetch(p, 1, __ATOMIC_SEQ_CST));
}
BRIDGE(b_atomic_cas64)
{
    uint64_t expected = (uint64_t)AQ(c, 0);
    uint64_t *p = (uint64_t *)g2h(A(c, 4));
    R32(c, __atomic_compare_exchange_n(p, &expected, (uint64_t)AQ(c, 2), 0, __ATOMIC_SEQ_CST,
                                       __ATOMIC_SEQ_CST));
}
BRIDGE(b_atomic_test_and_set)
{
    uint32_t n = A(c, 0);
    uint8_t *byte = (uint8_t *)g2h(A(c, 1) + (n >> 3));
    uint8_t mask = (uint8_t)(0x80u >> (n & 7));
    R32(c, (__atomic_fetch_or(byte, mask, __ATOMIC_SEQ_CST) & mask) != 0);
}
BRIDGE(b_atomic_test_and_clear)
{
    uint32_t n = A(c, 0);
    uint8_t *byte = (uint8_t *)g2h(A(c, 1) + (n >> 3));
    uint8_t mask = (uint8_t)(0x80u >> (n & 7));
    R32(c, (__atomic_fetch_and(byte, (uint8_t)~mask, __ATOMIC_SEQ_CST) & mask) != 0);
}
BRIDGE(b_memory_barrier) { l_memory_barrier(c->args); }
BRIDGE(b_spin_lock_try) { R32(c, l_spin_lock_try(c->args)); }
static uint32_t l_spin_lock_lock(const uint32_t *a)
{
    uint32_t *lock = g2h(a[0]);
    unsigned spins = 0;
    for (;;) {
        uint32_t expected = 0;
        if (__atomic_compare_exchange_n(lock, &expected, 1, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST)) break;
        if (++spins > 64) sched_yield();
    }
    return 0;
}
BRIDGE(b_spin_lock_lock) { l_spin_lock_lock(c->args); }
BRIDGE(b_spin_lock_unlock) { l_spin_lock_unlock(c->args); }

static pthread_mutex_t queue_lock = PTHREAD_MUTEX_INITIALIZER;

BRIDGE(b_atomic_enqueue)
{
    uint32_t head = A(c, 0), item = A(c, 1), offset = A(c, 2);
    pthread_mutex_lock(&queue_lock);
    gw32(item + offset, gr32(head));
    gw32(head, item);
    pthread_mutex_unlock(&queue_lock);
}
BRIDGE(b_atomic_dequeue)
{
    uint32_t head = A(c, 0), offset = A(c, 1);
    pthread_mutex_lock(&queue_lock);
    uint32_t item = gr32(head);
    if (item) gw32(head, gr32(item + offset));
    pthread_mutex_unlock(&queue_lock);
    R32(c, item);
}
/* first item, last item and a lock */
BRIDGE(b_atomic_fifo_enqueue)
{
    uint32_t queue = A(c, 0), item = A(c, 1), offset = A(c, 2);
    pthread_mutex_lock(&queue_lock);
    gw32(item + offset, 0);
    if (gr32(queue)) gw32(gr32(queue + 4) + offset, item);
    else gw32(queue, item);
    gw32(queue + 4, item);
    pthread_mutex_unlock(&queue_lock);
}
BRIDGE(b_atomic_fifo_dequeue)
{
    uint32_t queue = A(c, 0), offset = A(c, 1);
    pthread_mutex_lock(&queue_lock);
    uint32_t item = gr32(queue), next = item ? gr32(item + offset) : 0;
    if (item) gw32(queue, next);
    if (item && !next) gw32(queue + 4, 0);
    pthread_mutex_unlock(&queue_lock);
    R32(c, item);
}

static const struct bridge_def defs[] = {
    BFN("_pthread_mutex_init", b_mutex_init),
    BFN("_pthread_mutex_destroy", b_mutex_destroy),
    BFN("_pthread_mutex_lock", b_mutex_lock),
    BFN("_pthread_mutex_trylock", b_mutex_trylock),
    BFN("_pthread_mutex_unlock", b_mutex_unlock),
    BFN("_pthread_mutexattr_init", b_mutexattr_init),
    BFN("_pthread_mutexattr_destroy", b_mutexattr_destroy),
    BFN("_pthread_mutexattr_settype", b_mutexattr_settype),
    BFN("_pthread_mutexattr_gettype", b_mutexattr_gettype),
    BFN("_pthread_mutexattr_setpshared", b_mutexattr_setpshared),
    BFN("_pthread_mutexattr_getpshared", b_mutexattr_getpshared),
    BFN("_pthread_mutexattr_setprotocol", b_mutexattr_setprotocol),
    BFN("_pthread_mutexattr_getpolicy_np", b_mutexattr_getpolicy),
    BFN("_pthread_mutexattr_setpolicy_np", b_mutexattr_setpolicy),
    BFN("_pthread_attr_set_qos_class_np", b_attr_set_qos_class),
    BFN("_pthread_attr_get_qos_class_np", b_attr_get_qos_class),
    BFN("_pthread_get_qos_class_np", b_get_qos_class),
    BFN("_pthread_override_qos_class_start_np", b_override_qos_class_start),
    BFN("_pthread_override_qos_class_end_np", b_override_qos_class_end),
    BFN("_pthread_mutexattr_getprotocol", b_mutexattr_getprotocol),
    BFN("_pthread_mutexattr_setprioceiling", b_mutexattr_setprioceiling),
    BFN("_pthread_mutexattr_getprioceiling", b_mutexattr_getprioceiling),
    BFN("_pthread_mutex_getprioceiling", b_mutex_getprioceiling),
    BFN("_pthread_mutex_setprioceiling", b_mutex_setprioceiling),
    BFN("_pthread_condattr_init", b_condattr_init),
    BFN("_pthread_condattr_destroy", b_attr_noop),
    BFN("_pthread_condattr_setpshared", b_condattr_setpshared),
    BFN("_pthread_condattr_getpshared", b_condattr_getpshared),
    BFN("_pthread_rwlockattr_init", b_rwlockattr_init),
    BFN("_pthread_rwlockattr_destroy", b_rwlockattr_destroy),
    BFN("_pthread_rwlockattr_getpshared", b_rwlockattr_getpshared),
    BFN("_pthread_rwlockattr_setpshared", b_rwlockattr_setpshared),
    BFN("_pthread_attr_getguardsize", b_attr_getguardsize),
    BFN("_pthread_attr_setguardsize", b_attr_setguardsize),
    BFN("_pthread_attr_getinheritsched", b_attr_getinheritsched),
    BFN("_pthread_attr_getschedparam", b_attr_getschedparam),
    BFN("_pthread_attr_getschedpolicy", b_attr_getschedpolicy),
    BFN("_pthread_attr_getscope", b_attr_getscope),
    BFN("_pthread_attr_getstack", b_attr_getstack),
    BFN("_pthread_attr_setstack", b_attr_setstack),
    BFN("_pthread_attr_getstackaddr", b_attr_getstackaddr),
    BFN("_pthread_attr_setstackaddr", b_attr_setstackaddr),
    BFN("_pthread_getconcurrency", b_getconcurrency),
    BFN("_pthread_setconcurrency", b_setconcurrency),
    BFN("_pthread_yield_np", b_yield_np),
    BFN("_pthread_is_threaded_np", b_is_threaded_np),
    BFN("_pthread_getname_np", b_getname_np),
    BFN("_pthread_from_mach_thread_np", b_from_mach_thread_np),
    BFN("_pthread_cond_signal_thread_np", b_cond_signal_thread_np),
    BFN("_pthread_getugid_np", b_getugid_np),
    BFN("_pthread_setugid_np", b_setugid_np),
    BFN("_pthread_atfork", b_atfork),
    BFN("_pthread_cond_init", b_cond_init),
    BFN("_pthread_cond_destroy", b_cond_destroy),
    BFN("_pthread_cond_signal", b_cond_signal),
    BFN("_pthread_cond_broadcast", b_cond_broadcast),
    BFN("_pthread_cond_wait", b_cond_wait),
    BFN("_pthread_cond_timedwait", b_cond_timedwait),
    BFN("_pthread_cond_timedwait_relative_np", b_cond_timedwait_relative),
    BFN("_pthread_rwlock_init", b_rwlock_init),
    BFN("_pthread_rwlock_destroy", b_rwlock_destroy),
    BFN("_pthread_rwlock_rdlock", b_rwlock_rdlock),
    BFN("_pthread_rwlock_wrlock", b_rwlock_wrlock),
    BFN("_pthread_rwlock_tryrdlock", b_rwlock_tryrdlock),
    BFN("_pthread_rwlock_trywrlock", b_rwlock_trywrlock),
    BFN("_pthread_rwlock_unlock", b_rwlock_unlock),
    BFN("_pthread_once", b_once),
    BFN("_pthread_key_create", b_key_create),
    BFN("_pthread_key_delete", b_key_delete),
    BFN("_pthread_getspecific", b_getspecific),
    BFN("_s32_tlv_address", b_tlv_address),
    BFN("__tlv_bootstrap", b_tlv_bootstrap),
    BFN("__tlv_atexit", b_tlv_atexit),
    BFN("_pthread_setspecific", b_setspecific),
    BFN("_MPAllocateTaskStorageIndex", b_MPAllocateTaskStorageIndex),
    BFN("_MPDeallocateTaskStorageIndex", b_MPDeallocateTaskStorageIndex),
    BFN("_MPGetTaskStorageValue", b_MPGetTaskStorageValue),
    BFN("_MPSetTaskStorageValue", b_MPSetTaskStorageValue),
    BFN("_pthread_create", b_create),
    BFN("_pthread_create_from_mach_thread", b_create),
    BFN("_pthread_join", b_join),
    BFN("_pthread_detach", b_detach),
    BFN("_pthread_self", b_self),
    BFN("_pthread_equal", b_equal),
    BFN("_pthread_exit", b_exit),
    BFN("_pthread_main_np", b_main_np),
    BFN("_pthread_mach_thread_np", b_mach_thread_np),
    BFN("_pthread_setname_np", b_setname_np),
    BFN("_pthread_threadid_np", b_threadid_np),
    BFN("_pthread_get_stacksize_np", b_get_stacksize_np),
    BFN("_pthread_get_stackaddr_np", b_get_stackaddr_np),
    BFN("_pthread_attr_init", b_attr_init),
    BFN("_pthread_attr_destroy", b_attr_destroy),
    BFN("_pthread_attr_setdetachstate", b_attr_setdetachstate),
    BFN("_pthread_attr_getdetachstate", b_attr_getdetachstate),
    BFN("_pthread_attr_setstacksize", b_attr_setstacksize),
    BFN("_pthread_attr_getstacksize", b_attr_getstacksize),
    BFN("_pthread_attr_setscope", b_attr_setscope),
    BFN("_pthread_attr_setschedparam", b_attr_setschedparam),
    BFN("_pthread_attr_setschedpolicy", b_attr_setschedpolicy),
    BFN("_pthread_attr_setinheritsched", b_attr_setinheritsched),
    BFN("_pthread_setschedparam", b_setschedparam),
    BFN("_pthread_getschedparam", b_getschedparam),
    BFN("_pthread_setcancelstate", b_setcancelstate),
    BFN("_pthread_setcanceltype", b_setcanceltype),
    BFN("_pthread_testcancel", b_testcancel),
    BFN("_pthread_cancel", b_cancel),
    BFN("_pthread_create_suspended_np", b_create_suspended),
    BFN("_thread_resume", b_thread_resume),
    BFN("_thread_suspend", b_thread_suspend),
    BFN("_thread_terminate", b_thread_terminate),
    BFN("_sched_yield", b_sched_yield),
    BFN("_OSAtomicAdd32", b_atomic_add32),
    BFN("_OTAtomicAdd32", b_atomic_add32),
    BFN("_OTCompareAndSwap32", b_atomic_cas32),
    BFN("_OTCompareAndSwapPtr", b_atomic_cas32),
    BFN("_OSAtomicAdd32Barrier", b_atomic_add32),
    BFN("_OSAtomicIncrement32", b_atomic_increment32),
    BFN("_OSAtomicIncrement32Barrier", b_atomic_increment32),
    BFN("_OSAtomicDecrement32", b_atomic_decrement32),
    BFN("_OSAtomicDecrement32Barrier", b_atomic_decrement32),
    BFN("_OSAtomicOr32", b_atomic_or32),
    BFN("_OSAtomicOr32Barrier", b_atomic_or32),
    BFN("_OSAtomicAnd32", b_atomic_and32),
    BFN("_OSAtomicAnd32Barrier", b_atomic_and32),
    BFN("_OSAtomicXor32", b_atomic_xor32),
    BFN("_OSAtomicXor32Barrier", b_atomic_xor32),
    BFN("_OSAtomicOr32Orig", b_atomic_or32_orig),
    BFN("_OSAtomicOr32OrigBarrier", b_atomic_or32_orig),
    BFN("_OSAtomicAnd32Orig", b_atomic_and32_orig),
    BFN("_OSAtomicAnd32OrigBarrier", b_atomic_and32_orig),
    BFN("_OSAtomicXor32Orig", b_atomic_xor32_orig),
    BFN("_OSAtomicXor32OrigBarrier", b_atomic_xor32_orig),
    BFN("_OSAtomicCompareAndSwap32", b_atomic_cas32),
    BFN("_OSAtomicCompareAndSwap32Barrier", b_atomic_cas32),
    BFN("_OSAtomicCompareAndSwapInt", b_atomic_cas32),
    BFN("_OSAtomicCompareAndSwapIntBarrier", b_atomic_cas32),
    BFN("_OSAtomicCompareAndSwapLong", b_atomic_cas32),
    BFN("_OSAtomicCompareAndSwapLongBarrier", b_atomic_cas32),
    BFN("_OSAtomicCompareAndSwapPtr", b_atomic_cas32),
    BFN("_OSAtomicCompareAndSwapPtrBarrier", b_atomic_cas32),
    BFN("_OSAtomicAdd64", b_atomic_add64),
    BFN("_OSAtomicAdd64Barrier", b_atomic_add64),
    BFN("_OSAtomicIncrement64", b_atomic_increment64),
    BFN("_OSAtomicIncrement64Barrier", b_atomic_increment64),
    BFN("_OSAtomicDecrement64", b_atomic_decrement64),
    BFN("_OSAtomicDecrement64Barrier", b_atomic_decrement64),
    BFN("_OSAtomicCompareAndSwap64", b_atomic_cas64),
    BFN("_OSAtomicCompareAndSwap64Barrier", b_atomic_cas64),
    BFN("_OSAtomicTestAndSet", b_atomic_test_and_set),
    BFN("_OSAtomicTestAndSetBarrier", b_atomic_test_and_set),
    BFN("_OSAtomicTestAndClear", b_atomic_test_and_clear),
    BFN("_OSAtomicTestAndClearBarrier", b_atomic_test_and_clear),
    BFN("_OSMemoryBarrier", b_memory_barrier),
    BFN("_OSSpinLockTry", b_spin_lock_try),
    BFN("_OSSpinLockLock", b_spin_lock_lock),
    BFN("_OSSpinLockUnlock", b_spin_lock_unlock),
    BFN("__spin_lock_try", b_spin_lock_try),
    BFN("__spin_lock", b_spin_lock_lock),
    BFN("__spin_unlock", b_spin_lock_unlock),
    BFN("_spin_lock", b_spin_lock_lock),
    BFN("_spin_unlock", b_spin_lock_unlock),
    BFN("_OSAtomicEnqueue", b_atomic_enqueue),
    BFN("_OSAtomicDequeue", b_atomic_dequeue),
    BFN("_OSAtomicFifoEnqueue", b_atomic_fifo_enqueue),
    BFN("_OSAtomicFifoDequeue", b_atomic_fifo_dequeue),
};

const struct bridge_leaf bridge_thread_leaves[] = {
    {b_getspecific, l_getspecific}, {b_setspecific, l_setspecific},
    {b_MPGetTaskStorageValue, l_MPGetTaskStorageValue}, {b_MPSetTaskStorageValue, l_MPSetTaskStorageValue}, {b_equal, l_equal}, {b_self, l_self}, {b_mutex_lock, l_mutex_lock}, {b_mutex_trylock, l_mutex_trylock},
    {b_mutex_unlock, l_mutex_unlock}, {b_atomic_add32, l_atomic_add32}, {b_atomic_increment32, l_atomic_increment32},
    {b_atomic_decrement32, l_atomic_decrement32}, {b_atomic_cas32, l_atomic_cas32},
    {b_memory_barrier, l_memory_barrier}, {b_spin_lock_try, l_spin_lock_try}, {b_spin_lock_lock, l_spin_lock_lock}, {b_spin_lock_unlock, l_spin_lock_unlock},
};
const unsigned bridge_thread_leaf_count = sizeof(bridge_thread_leaves) / sizeof(bridge_thread_leaves[0]);

void bridge_pthread_register(void)
{
    s32_fork_lock(&objects_lock, 0);
    s32_fork_lock(&once_lock, 1);
    s32_fork_lock(&keys_lock, 0);
    s32_fork_lock(&threads_lock, 0);
    bridge_register(defs, sizeof(defs) / sizeof(defs[0]));
}
