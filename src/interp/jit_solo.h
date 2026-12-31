/* Accesses need x86's order only where someone else sees the memory. While the program has had one guest thread and has
   not shared memory with another process or a driver, its ordered accesses are written plain, which is two bits of
   the instruction, and marked in a bitmap of its code memory; jit_share sets the two bits before that ends. */

static int jit_order = 1, jit_order_always;

enum { JIT_SOLO_WORDS = JIT_SIZE / 128 };
static struct ithread *jit_solo;
static uint32_t *jit_solo_map;

static inline uint32_t *jit_solo_word(const struct ithread *t, const uint32_t *at, uint32_t *bit)
{
    size_t n = (size_t)(at - (const uint32_t *)(const void *)t->jit_base);
    *bit = 1u << (n & 31);
    return &jit_solo_map[n >> 5];
}

static void jit_solo_mark(const struct ithread *t, const uint32_t *at)
{
    uint32_t bit, *word = jit_solo_word(t, at, &bit);
    *word |= bit;
}

static int jit_solo_marked(const struct ithread *t, const uint32_t *at)
{
    uint32_t bit;
    return __atomic_load_n(&jit_solo, __ATOMIC_RELAXED) == t && (*jit_solo_word(t, at, &bit) & bit);
}

/* nothing is marked between two places of the code memory, and nothing that counts right after them */
static void jit_solo_clear(const struct ithread *t, const uint8_t *from, const uint8_t *to)
{
    if (from >= to) return;
    size_t first = (size_t)(from - t->jit_base) / 128, last = (size_t)(to - 1 - t->jit_base) / 128;
    uint32_t bit, *word = jit_solo_word(t, (const uint32_t *)(const void *)from, &bit);
    *word &= bit - 1;
    if (last > first) memset(word + 1, 0, (last - first) * 4);
}

static void jit_wx(int writable);
static void jit_share_indexed(struct ithread *t, uint32_t *site);
static void jit_share_retranslate(struct ithread *t);
static pthread_mutex_t jwp_lock;
static pthread_mutex_t jit_solo_lock = PTHREAD_MUTEX_INITIALIZER;
static int jit_shared;

/* A second guest thread is about to run, or memory is about to be shared. */
static void jit_share(void)
{
    if (__atomic_load_n(&jit_shared, __ATOMIC_ACQUIRE)) return;
    s32_lock(&jit_solo_lock);
    struct ithread *t = jit_solo;
    if (t) {
        s32_lock(&jwp_lock);
        thread_act_t thread = pthread_equal(t->jit_host, pthread_self()) ? MACH_PORT_NULL : pthread_mach_thread_np(t->jit_host);
        if (thread != MACH_PORT_NULL && thread_suspend(thread) == KERN_SUCCESS) {
            /* it has stopped once its state can be read */
            arm_thread_state64_t state;
            mach_msg_type_number_t count = ARM_THREAD_STATE64_COUNT;
            thread_get_state(thread, ARM_THREAD_STATE64, (thread_state_t)&state, &count);
        } else {
            thread = MACH_PORT_NULL;
        }
        __atomic_store_n(&jit_solo, NULL, __ATOMIC_SEQ_CST);
        uint32_t *code = (uint32_t *)(void *)t->jit_base;
        t->jit_indexed = 0;
        jit_wx(1);
        for (size_t w = 0; w < JIT_SOLO_WORDS; ++w) {
            if (!jit_solo_map[w]) continue;
            for (uint32_t bits = jit_solo_map[w]; bits; bits &= bits - 1) {
                uint32_t *at = &code[32 * w + (unsigned)__builtin_ctz(bits)];
                if ((*at & 0x3F200C00u) == 0x38000000u) *at ^= 0x21000000u;
                else if ((*at & 0x3F200C00u) == 0x38200800u) jit_share_indexed(t, at);
            }
            sys_icache_invalidate(&code[32 * w], 128);
        }
        jit_wx(0);
        jit_share_retranslate(t);
        if (thread != MACH_PORT_NULL) thread_resume(thread);
        s32_unlock(&jwp_lock);
    }
    __atomic_store_n(&jit_shared, 1, __ATOMIC_RELEASE);
    s32_unlock(&jit_solo_lock);
}

static void jit_solo_begin(struct ithread *t)
{
    t->jit_host = pthread_self();
    if (!jit_order || jit_order_always) return;
    s32_lock(&jit_solo_lock);
    if (!jit_shared && !jit_solo_map) {
        void *map = mmap(NULL, JIT_SOLO_WORDS * 4 + 64, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, S32_VM(S32_VM_TRANSLATOR_TABLES), 0);
        if (map != MAP_FAILED) {
            jit_solo_map = map;
            __atomic_store_n(&jit_solo, t, __ATOMIC_SEQ_CST);
        }
    }
    s32_unlock(&jit_solo_lock);
}

static void jit_solo_end(struct ithread *t)
{
    s32_lock(&jit_solo_lock);
    if (jit_solo == t) __atomic_store_n(&jit_solo, NULL, __ATOMIC_SEQ_CST);
    s32_unlock(&jit_solo_lock);
}
