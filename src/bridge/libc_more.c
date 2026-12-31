#include "bridge.h"
#include "format.h"
#include "handles.h"
#include "../host.h"
#include "../loader/loader.h"
#include "../log.h"
#include "../record.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <getopt.h>
#include <inttypes.h>
#include <langinfo.h>
#include <limits.h>
#include <pthread.h>
#include <runetype.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/syscall.h>
#include <sys/sysctl.h>
#include <time.h>
#include <unistd.h>
#include <wchar.h>
#include <xlocale.h>

#pragma clang diagnostic ignored "-Wdeprecated-declarations"

#define optarg S32_SYMBOL(char *, "optarg")
#define optind S32_SYMBOL(int, "optind")
#define opterr S32_SYMBOL(int, "opterr")
#define optopt S32_SYMBOL(int, "optopt")
#define optreset S32_SYMBOL(int, "optreset")
#define suboptarg S32_SYMBOL(char *, "suboptarg")

static uint32_t optarg_cell, optind_cell, opterr_cell, optopt_cell, optreset_cell, suboptarg_cell;

static void init_optarg(uint32_t a) { optarg_cell = a; }
static void init_optind(uint32_t a) { optind_cell = a; gw32(a, 1); }
static void init_opterr(uint32_t a) { opterr_cell = a; gw32(a, 1); }
static void init_optopt(uint32_t a) { optopt_cell = a; }
static void init_optreset(uint32_t a) { optreset_cell = a; }
static void init_suboptarg(uint32_t a) { suboptarg_cell = a; }

static uint32_t cell(uint32_t *slot, const char *name)
{
    if (!*slot) bridge_lookup(name);
    return *slot;
}

static char **host_vector(uint32_t vector, int count)
{
    char **out = calloc((size_t)(count > 0 ? count : 0) + 1, sizeof(char *));
    for (int k = 0; k < count; ++k) out[k] = gp(gr32(vector + 4 * (uint32_t)k));
    return out;
}

static uint32_t guest_inside(const char *p) { return p && h_in_guest(p) ? h2g(p) : 0; }

static pthread_mutex_t getopt_lock = PTHREAD_MUTEX_INITIALIZER;

typedef int long_options(int, char *const *, const char *, const struct option *, int *);

static struct option *host_options(uint32_t options)
{
    uint32_t count = 0;
    while (options && gr32(options + 16 * count)) ++count;
    struct option *out = calloc(count + 1, sizeof(*out));
    for (uint32_t k = 0; k < count; ++k) {
        uint32_t at = options + 16 * k;
        out[k] = (struct option){gp(gr32(at)), (int)gr32(at + 4), gp(gr32(at + 8)), (int)gr32(at + 12)};
    }
    return out;
}

static void next_option(struct gcall *c, long_options *parse)
{
    int argc = (int)A(c, 0);
    uint32_t argv = A(c, 1);
    pthread_mutex_lock(&getopt_lock);
    char **host = host_vector(argv, argc);
    optind = (int)gr32(cell(&optind_cell, "_optind"));
    opterr = (int)gr32(cell(&opterr_cell, "_opterr"));
    optreset = (int)gr32(cell(&optreset_cell, "_optreset"));
    fflush(stdout);
    const char *letters = AS(c, 2) ? AS(c, 2) : "";
    struct option *options = parse ? host_options(A(c, 3)) : NULL;
    int r = parse ? parse(argc, host, letters, options, AP(c, 4)) : getopt(argc, host, letters);
    free(options);
    gw32(optind_cell, (uint32_t)optind);
    gw32(optopt_cell ? optopt_cell : cell(&optopt_cell, "_optopt"), (uint32_t)optopt);
    gw32(optreset_cell, (uint32_t)optreset);
    gw32(cell(&optarg_cell, "_optarg"), guest_inside(optarg));
    for (int k = 0; k < argc; ++k) gw32(argv + 4 * (uint32_t)k, guest_inside(host[k]));
    free(host);
    pthread_mutex_unlock(&getopt_lock);
    R32(c, (uint32_t)r);
}

BRIDGE(b_getopt) { next_option(c, NULL); }
BRIDGE(b_getopt_long) { next_option(c, getopt_long); }
BRIDGE(b_getopt_long_only) { next_option(c, getopt_long_only); }

BRIDGE(b_sl_init)
{
    uint32_t list = gcalloc(1, 12);
    gw32(list, gcalloc(20, 4));
    gw32(list + 4, 20);
    R32(c, list);
}

BRIDGE(b_sl_add)
{
    uint32_t list = A(c, 0), count = gr32(list + 8), room = gr32(list + 4);
    if (count == room) {
        gw32(list, grealloc(gr32(list), 4 * (room + 20)));
        gw32(list + 4, room + 20);
    }
    gw32(gr32(list) + 4 * count, A(c, 1));
    gw32(list + 8, count + 1);
    R32(c, 0);
}

BRIDGE(b_sl_free)
{
    uint32_t list = A(c, 0), strings = list ? gr32(list) : 0;
    if (!list) return;
    for (uint32_t k = 0; strings && A(c, 1) && k < gr32(list + 8); ++k) gfree(gr32(strings + 4 * k));
    if (strings) gfree(strings);
    gfree(list);
}

BRIDGE(b_sl_find)
{
    uint32_t list = A(c, 0), found = 0;
    for (uint32_t k = 0; k < gr32(list + 8) && !found; ++k) {
        uint32_t text = gr32(gr32(list) + 4 * k);
        if (!strcmp(g2h(text), AS(c, 1))) found = text;
    }
    R32(c, found);
}

BRIDGE(b_getsubopt)
{
    uint32_t option_cell = A(c, 0), tokens = A(c, 1), value_cell = A(c, 2);
    int count = 0;
    while (tokens && gr32(tokens + 4 * (uint32_t)count)) ++count;
    char **host = host_vector(tokens, count);
    char *option = option_cell ? gp(gr32(option_cell)) : NULL;
    char *value = NULL;
    int r = option ? getsubopt(&option, host, &value) : -1;
    if (option_cell) gw32(option_cell, option ? h2g(option) : 0);
    if (value_cell) gw32(value_cell, value ? h2g(value) : 0);
    if (suboptarg_cell || bridge_lookup("_suboptarg")) gw32(suboptarg_cell, suboptarg && h_in_guest(suboptarg) ? h2g(suboptarg) : 0);
    free(host);
    R32(c, (uint32_t)r);
}

static uint32_t progname_cell(void) { return bridge_lookup("___progname"); }

BRIDGE(b_getprogname) { R32(c, gr32(progname_cell())); }

BRIDGE(b_setprogname)
{
    uint32_t name = A(c, 0);
    if (!name) return;
    const char *text = g2h(name);
    const char *slash = strrchr(text, '/');
    gw32(progname_cell(), slash ? name + (uint32_t)(slash + 1 - text) : name);
}

BRIDGE(b_atexit_b)
{
    uint32_t block = A(c, 0);
    uint32_t copy_fn = loader_lookup_global("__Block_copy");
    if (block && copy_fn) block = (uint32_t)cpu_call(copy_fn, &block, 1);
    if (block) s32_add_exit_handler(gr32(block + 12), block, 1);
    R32(c, block ? 0 : (uint32_t)-1);
}

BRIDGE(b_panic)
{
    struct gva va = {c->sp + 8};
    struct s32_buffer text;
    s32_buffer_init(&text);
    s32_format(&text, AS(c, 0) ? AS(c, 0) : "", &va);
    fflush(stdout);
    fprintf(stderr, "panic: %s\n", text.data);
    s32_buffer_free(&text);
    cpu_report_current("panic()");
    fflush(stderr);
    s32_guest_abort("panic()", c->ret);
}

BRIDGE(b_runetype) { R32(c, (uint32_t)___runetype((__darwin_ct_rune_t)A(c, 0))); }
BRIDGE(b_tolower3) { R32(c, (uint32_t)___tolower((__darwin_ct_rune_t)A(c, 0))); }
BRIDGE(b_toupper3) { R32(c, (uint32_t)___toupper((__darwin_ct_rune_t)A(c, 0))); }

static uint32_t thread_text(uint32_t *slot, const char *text)
{
    if (*slot) gfree(*slot);
    *slot = text ? gstrdup(text) : 0;
    return *slot;
}

BRIDGE(b_crypt)
{
    static __thread uint32_t copy;
    const char *r = AS(c, 0) && AS(c, 1) ? crypt(AS(c, 0), AS(c, 1)) : NULL;
    if (!r) guest_set_errno(errno);
    R32(c, thread_text(&copy, r));
}

BRIDGE(b_getusershell)
{
    static __thread uint32_t copy;
    R32(c, thread_text(&copy, getusershell()));
}

BRIDGE(b_l64a)
{
    static __thread uint32_t copy;
    R32(c, thread_text(&copy, l64a((long)(int32_t)A(c, 0))));
}

BRIDGE(b_asctime_r)
{
    struct tm h;
    s32_tm_from_guest(A(c, 0), &h);
    char buffer[64];
    if (!asctime_r(&h, buffer) || !A(c, 1)) {
        R32(c, 0);
        return;
    }
    strcpy(AP(c, 1), buffer);
    R32(c, A(c, 1));
}

BRIDGE(b_ctime_r)
{
    time_t t = (time_t)(int32_t)gr32(A(c, 0));
    char buffer[64];
    if (!ctime_r(&t, buffer) || !A(c, 1)) {
        R32(c, 0);
        return;
    }
    strcpy(AP(c, 1), buffer);
    R32(c, A(c, 1));
}

BRIDGE(b_timelocal)
{
    struct tm h;
    s32_tm_from_guest(A(c, 0), &h);
    time_t t = timelocal(&h);
    s32_tm_to_guest(&h, A(c, 0));
    R32(c, (uint32_t)t);
}

BRIDGE(b_strptime)
{
    struct tm h;
    s32_tm_from_guest(A(c, 2), &h);
    char *r = AS(c, 0) && AS(c, 1) ? strptime(AS(c, 0), AS(c, 1), &h) : NULL;
    s32_tm_to_guest(&h, A(c, 2));
    R32(c, r ? h2g(r) : 0);
}

BRIDGE(b_getdate)
{
    static __thread uint32_t result;
    struct tm *h = AS(c, 0) ? getdate(AS(c, 0)) : NULL;
    if (!h) {
        R32(c, 0);
        return;
    }
    if (!result) result = gcalloc(1, 44);
    s32_tm_to_guest(h, result);
    R32(c, result);
}

BRIDGE(b_wcsftime)
{
    struct tm h;
    s32_tm_from_guest(A(c, 3), &h);
    R32(c, A(c, 0) && A(c, 2) ? (uint32_t)wcsftime(AP(c, 0), A(c, 1), AP(c, 2), &h) : 0);
}

BRIDGE(b_imaxabs)
{
    int64_t v = AQ(c, 0);
    R64(c, (uint64_t)(v < 0 ? -v : v));
}

static void division(struct gcall *c)
{
    uint32_t out = A(c, 0);
    int64_t n = AQ(c, 1), d = AQ(c, 3);
    if (out) {
        gw64(out, (uint64_t)(d ? n / d : 0));
        gw64(out + 8, (uint64_t)(d ? n % d : 0));
    }
    c->eax = out;
    c->pop = 4;
}

BRIDGE(b_lldiv) { division(c); }
BRIDGE(b_imaxdiv) { division(c); }

BRIDGE(b_memccpy)
{
    if (!A(c, 0) || !A(c, 1)) {
        R32(c, 0);
        return;
    }
    void *r = memccpy(AP(c, 0), AP(c, 1), (int)A(c, 2), A(c, 3));
    R32(c, r ? h2g(r) : 0);
}

static uint32_t random_token;
static char *random_token_state;

static uint32_t guest_state(char *host)
{
    if (!host) return 0;
    if (h_in_guest(host)) return h2g(host);
    if (!random_token) random_token = bridge_data_alloc(16);
    random_token_state = host;
    return random_token;
}

static char *host_state(uint32_t guest)
{
    if (guest && guest == random_token) return random_token_state;
    return gp(guest);
}

BRIDGE(b_initstate)
{
    char *previous = A(c, 1) ? initstate(A(c, 0), AP(c, 1), A(c, 2)) : NULL;
    R32(c, guest_state(previous));
}

BRIDGE(b_setstate)
{
    char *state = host_state(A(c, 0));
    char *previous = state ? setstate(state) : NULL;
    R32(c, guest_state(previous));
}

BRIDGE(b_seed48)
{
    static __thread uint32_t copy;
    if (!copy) copy = gcalloc(1, 8);
    unsigned short seed[3] = {gr16(A(c, 0)), gr16(A(c, 0) + 2), gr16(A(c, 0) + 4)};
    unsigned short *previous = seed48(seed);
    for (int k = 0; k < 3; ++k) gw16(copy + 2 * (uint32_t)k, previous[k]);
    R32(c, copy);
}

static size_t guest_wcslen(uint32_t s)
{
    size_t n = 0;
    while (gr32(s + 4 * (uint32_t)n)) ++n;
    return n;
}

BRIDGE(b_wcsncat)
{
    uint32_t dst = A(c, 0), src = A(c, 1), n = A(c, 2);
    uint32_t end = dst + 4 * (uint32_t)guest_wcslen(dst);
    uint32_t k = 0;
    for (; k < n && gr32(src + 4 * k); ++k) gw32(end + 4 * k, gr32(src + 4 * k));
    gw32(end + 4 * k, 0);
    R32(c, dst);
}

BRIDGE(b_wcspbrk)
{
    wchar_t *r = A(c, 0) && A(c, 1) ? wcspbrk(AP(c, 0), AP(c, 1)) : NULL;
    R32(c, r ? h2g(r) : 0);
}

BRIDGE(b_wcstok)
{
    uint32_t last_cell = A(c, 2);
    wchar_t *last = last_cell ? gp(gr32(last_cell)) : NULL;
    wchar_t *r = wcstok(AP(c, 0), AP(c, 1), &last);
    if (last_cell) gw32(last_cell, last ? h2g(last) : 0);
    R32(c, r ? h2g(r) : 0);
}

static void store_end(struct gcall *c, unsigned index, const wchar_t *end)
{
    if (A(c, index)) gw32(A(c, index), end ? h2g(end) : A(c, 0));
}

BRIDGE(b_wcstoll)
{
    wchar_t *end = NULL;
    errno = 0;
    long long v = wcstoll(AP(c, 0), &end, (int)A(c, 2));
    if (errno) guest_set_errno(errno);
    store_end(c, 1, end);
    R64(c, (uint64_t)v);
}

BRIDGE(b_wcstoull)
{
    wchar_t *end = NULL;
    errno = 0;
    unsigned long long v = wcstoull(AP(c, 0), &end, (int)A(c, 2));
    if (errno) guest_set_errno(errno);
    store_end(c, 1, end);
    R64(c, v);
}

BRIDGE(b_wcstoimax)
{
    wchar_t *end = NULL;
    errno = 0;
    intmax_t v = wcstoimax(AP(c, 0), &end, (int)A(c, 2));
    if (errno) guest_set_errno(errno);
    store_end(c, 1, end);
    R64(c, (uint64_t)v);
}

BRIDGE(b_wcstoumax)
{
    wchar_t *end = NULL;
    errno = 0;
    uintmax_t v = wcstoumax(AP(c, 0), &end, (int)A(c, 2));
    if (errno) guest_set_errno(errno);
    store_end(c, 1, end);
    R64(c, v);
}

BRIDGE(b_wcstoul)
{
    wchar_t *end = NULL;
    errno = 0;
    unsigned long long v = wcstoull(AP(c, 0), &end, (int)A(c, 2));
    int error = errno;
    uint32_t result;
    if (error == ERANGE || (v > UINT32_MAX && v < 0xffffffff00000001ull)) {
        error = ERANGE;
        result = UINT32_MAX;
    } else {
        result = (uint32_t)v;
    }
    if (error) guest_set_errno(error);
    store_end(c, 1, end);
    R32(c, result);
}

BRIDGE(b_mbsnrtowcs)
{
    uint32_t source_cell = A(c, 1);
    const char *source = source_cell ? gp(gr32(source_cell)) : NULL;
    const char *before = source;
    size_t r = source ? mbsnrtowcs(AP(c, 0), &source, A(c, 2), A(c, 3), AP(c, 4)) : (size_t)-1;
    if (source_cell && before) gw32(source_cell, source ? gr32(source_cell) + (uint32_t)(source - before) : 0);
    if (r == (size_t)-1) guest_set_errno(errno);
    R32(c, (uint32_t)r);
}

BRIDGE(b_wcsnrtombs)
{
    uint32_t source_cell = A(c, 1);
    const wchar_t *source = source_cell ? gp(gr32(source_cell)) : NULL;
    const wchar_t *before = source;
    size_t r = source ? wcsnrtombs(AP(c, 0), &source, A(c, 2), A(c, 3), AP(c, 4)) : (size_t)-1;
    if (source_cell && before)
        gw32(source_cell, source ? gr32(source_cell) + 4 * (uint32_t)(source - before) : 0);
    if (r == (size_t)-1) guest_set_errno(errno);
    R32(c, (uint32_t)r);
}

static char **guest_strings(uint32_t vector)
{
    size_t n = 0;
    while (vector && gr32(vector + 4 * (uint32_t)n)) ++n;
    char **out = calloc(n + 1, sizeof(char *));
    for (size_t k = 0; k < n; ++k) out[k] = g2h(gr32(vector + 4 * (uint32_t)k));
    return out;
}

static void record_out(uint32_t out, char *record, int free_host)
{
    if (out) gw32(out, record ? gstrdup(record) : 0);
    if (record && free_host) free(record);
}

BRIDGE(b_cgetent)
{
    char **databases = guest_strings(A(c, 1));
    char *record = NULL;
    int r = AS(c, 2) ? cgetent(&record, databases, AS(c, 2)) : -1;
    record_out(A(c, 0), r >= 0 ? record : NULL, 1);
    free(databases);
    R32(c, (uint32_t)r);
}

BRIDGE(b_cgetfirst)
{
    char **databases = guest_strings(A(c, 1));
    char *record = NULL;
    int r = cgetfirst(&record, databases);
    record_out(A(c, 0), r > 0 ? record : NULL, 1);
    free(databases);
    R32(c, (uint32_t)r);
}

BRIDGE(b_cgetnext)
{
    char **databases = guest_strings(A(c, 1));
    char *record = NULL;
    int r = cgetnext(&record, databases);
    record_out(A(c, 0), r > 0 ? record : NULL, 1);
    free(databases);
    R32(c, (uint32_t)r);
}

BRIDGE(b_cgetcap)
{
    char *r = AP(c, 0) && AS(c, 1) ? cgetcap(AP(c, 0), AS(c, 1), (int)A(c, 2)) : NULL;
    R32(c, r ? h2g(r) : 0);
}

BRIDGE(b_cgetnum)
{
    long value = 0;
    int r = AP(c, 0) && AS(c, 1) ? cgetnum(AP(c, 0), AS(c, 1), &value) : -1;
    if (r >= 0 && A(c, 2)) gw32(A(c, 2), (uint32_t)value);
    R32(c, (uint32_t)r);
}

static void cget_string(struct gcall *c, int raw)
{
    char *value = NULL;
    int r = AP(c, 0) && AS(c, 1) ? (raw ? cgetustr(AP(c, 0), AS(c, 1), &value) : cgetstr(AP(c, 0), AS(c, 1), &value))
                                 : -1;
    record_out(A(c, 2), r >= 0 ? value : NULL, 1);
    R32(c, (uint32_t)r);
}

BRIDGE(b_cgetstr) { cget_string(c, 0); }
BRIDGE(b_cgetustr) { cget_string(c, 1); }

BRIDGE(b_sysctlnametomib)
{
    size_t size = A(c, 2) ? gr32(A(c, 2)) : 0;
    int r = AS(c, 0) ? s32_sysctlnametomib(AS(c, 0), AP(c, 1), &size) : -1;
    if (r) guest_set_errno(errno ? errno : EINVAL);
    else if (A(c, 2)) gw32(A(c, 2), (uint32_t)size);
    R32(c, (uint32_t)r);
}

static uint32_t vararg(struct gcall *c, unsigned k) { return gr32(c->sp + 8 + 4 * k); }

BRIDGE(b_syscall)
{
    int number = (int)A(c, 0);
    long r;
    switch (number) {
    case SYS_exit:
        bridge_note_exit("syscall exit", (int)vararg(c, 0), c->ret);
        s32_record_write();
        _exit((int)vararg(c, 0));
    case SYS_getpid: r = getpid(); break;
    case SYS_getppid: r = getppid(); break;
    case SYS_getuid: r = getuid(); break;
    case SYS_geteuid: r = geteuid(); break;
    case SYS_getgid: r = getgid(); break;
    case SYS_getegid: r = getegid(); break;
    case SYS_sync: sync(); r = 0; break;
    case SYS_close: r = close((int)vararg(c, 0)); break;
    case SYS_read: r = read((int)vararg(c, 0), gp(vararg(c, 1)), vararg(c, 2)); break;
    case SYS_write: r = write((int)vararg(c, 0), gp(vararg(c, 1)), vararg(c, 2)); break;
    case SYS___pthread_kill: r = syscall(SYS___pthread_kill, vararg(c, 0), vararg(c, 1)); break;
    case SYS_thread_selfid: {
        uint64_t id = 0;
        pthread_threadid_np(NULL, &id);
        R64(c, id);
        return;
    }
    default:
        errno = ENOSYS;
        r = -1;
        break;
    }
    if (r < 0) guest_set_errno(errno);
    R32(c, (uint32_t)r);
}

BRIDGE(b_nl_langinfo)
{
    static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
    static uint32_t cache[64];
    nl_item item = (nl_item)A(c, 0);
    const char *text = nl_langinfo(item);
    if (!text) text = "";
    if (item < 0 || item >= 64) {
        R32(c, gstrdup(text));
        return;
    }
    pthread_mutex_lock(&lock);
    if (!cache[item] || strcmp((const char *)g2h(cache[item]), text)) cache[item] = gstrdup(text);
    uint32_t result = cache[item];
    pthread_mutex_unlock(&lock);
    R32(c, result);
}

static uint32_t guest_locale(locale_t locale)
{
    if (locale == LC_GLOBAL_LOCALE) return 0xffffffffu;
    return locale ? handle_for_opaque(locale) : 0;
}

static locale_t host_locale(uint32_t locale)
{
    if (locale == 0xffffffffu) return LC_GLOBAL_LOCALE;
    return locale ? (locale_t)handle_host(locale) : NULL;
}

BRIDGE(b_newlocale) { R32(c, guest_locale(newlocale((int)A(c, 0), AS(c, 1), host_locale(A(c, 2))))); }
BRIDGE(b_duplocale) { R32(c, guest_locale(duplocale(host_locale(A(c, 0))))); }
void s32_thread_locale_changed(void);
void s32_check_ascii_case(void);
BRIDGE(b_uselocale)
{
    R32(c, guest_locale(uselocale(host_locale(A(c, 0)))));
    s32_thread_locale_changed();
    s32_check_ascii_case();
}

BRIDGE(b_freelocale)
{
    locale_t locale = host_locale(A(c, 0));
    if (!locale || locale == LC_GLOBAL_LOCALE) {
        R32(c, (uint32_t)-1);
        return;
    }
    handle_drop(A(c, 0));
    R32(c, (uint32_t)freelocale(locale));
}

BRIDGE(b_querylocale)
{
    static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
    static struct { char *text; uint32_t guest; } names[64];
    const char *name = querylocale((int)A(c, 0), host_locale(A(c, 1)));
    uint32_t result = 0;
    pthread_mutex_lock(&lock);
    for (int k = 0; name && k < 64; ++k) {
        if (!names[k].text) {
            names[k].text = strdup(name);
            names[k].guest = gstrdup(name);
        }
        if (!strcmp(names[k].text, name)) {
            result = names[k].guest;
            break;
        }
    }
    pthread_mutex_unlock(&lock);
    R32(c, result);
}

enum { NODE_KEY = 0, NODE_LEFT = 4, NODE_RIGHT = 8 };

static uint32_t tree_find(uint32_t key, uint32_t root, uint32_t compare, int insert)
{
    if (!root) return 0;
    while (gr32(root)) {
        uint32_t node = gr32(root);
        const uint32_t args[] = {key, gr32(node + NODE_KEY)};
        int r = (int)(uint32_t)cpu_call(compare, args, 2);
        if (!r) return node;
        root = node + (r < 0 ? NODE_LEFT : NODE_RIGHT);
    }
    if (!insert) return 0;
    uint32_t node = gmalloc(12);
    if (!node) return 0;
    gw32(node + NODE_KEY, key);
    gw32(node + NODE_LEFT, 0);
    gw32(node + NODE_RIGHT, 0);
    gw32(root, node);
    return node;
}

BRIDGE(b_tsearch) { R32(c, tree_find(A(c, 0), A(c, 1), A(c, 2), 1)); }
BRIDGE(b_tfind) { R32(c, tree_find(A(c, 0), A(c, 1), A(c, 2), 0)); }

BRIDGE(b_tdelete)
{
    uint32_t key = A(c, 0), root = A(c, 1), compare = A(c, 2);
    if (!root || !gr32(root)) {
        R32(c, 0);
        return;
    }
    uint32_t parent = root;
    for (;;) {
        uint32_t node = gr32(root);
        const uint32_t args[] = {key, gr32(node + NODE_KEY)};
        int r = (int)(uint32_t)cpu_call(compare, args, 2);
        if (!r) break;
        parent = node;
        root = node + (r < 0 ? NODE_LEFT : NODE_RIGHT);
        if (!gr32(root)) {
            R32(c, 0);
            return;
        }
    }
    uint32_t node = gr32(root), left = gr32(node + NODE_LEFT), right = gr32(node + NODE_RIGHT), replacement;
    if (!left) replacement = right;
    else if (!right) replacement = left;
    else if (!gr32(right + NODE_LEFT)) {
        gw32(right + NODE_LEFT, left);
        replacement = right;
    } else {
        uint32_t above = right, successor = gr32(right + NODE_LEFT);
        while (gr32(successor + NODE_LEFT)) {
            above = successor;
            successor = gr32(successor + NODE_LEFT);
        }
        gw32(above + NODE_LEFT, gr32(successor + NODE_RIGHT));
        gw32(successor + NODE_LEFT, left);
        gw32(successor + NODE_RIGHT, right);
        replacement = successor;
    }
    gfree(node);
    gw32(root, replacement);
    R32(c, parent);
}

static void tree_walk(uint32_t node, uint32_t action, uint32_t depth)
{
    if (!node) return;
    uint32_t left = gr32(node + NODE_LEFT), right = gr32(node + NODE_RIGHT);
    if (!left && !right) {
        const uint32_t args[] = {node, 3, depth};
        cpu_call(action, args, 3);
        return;
    }
    const uint32_t pre[] = {node, 0, depth}, post[] = {node, 1, depth}, end[] = {node, 2, depth};
    cpu_call(action, pre, 3);
    tree_walk(left, action, depth + 1);
    cpu_call(action, post, 3);
    tree_walk(right, action, depth + 1);
    cpu_call(action, end, 3);
}

BRIDGE(b_twalk)
{
    if (A(c, 1)) tree_walk(A(c, 0), A(c, 1), 0);
}

static const struct bridge_def defs[] = {
    BFN("_newlocale", b_newlocale),
    BFN("_duplocale", b_duplocale),
    BFN("_uselocale", b_uselocale),
    BFN("_freelocale", b_freelocale),
    BFN("_querylocale", b_querylocale),
    BFN("_tsearch", b_tsearch),
    BFN("_tfind", b_tfind),
    BFN("_tdelete", b_tdelete),
    BFN("_twalk", b_twalk),
    BFN("_nl_langinfo", b_nl_langinfo),
    BDATA("_optarg", 4, init_optarg),
    BDATA("_optind", 4, init_optind),
    BDATA("_opterr", 4, init_opterr),
    BDATA("_optopt", 4, init_optopt),
    BDATA("_optreset", 4, init_optreset),
    BDATA("_suboptarg", 4, init_suboptarg),
    BFN("_getopt", b_getopt),
    BFN("_getopt_long", b_getopt_long),
    BFN("_getopt_long_only", b_getopt_long_only),
    BFN("_sl_init", b_sl_init),
    BFN("_sl_add", b_sl_add),
    BFN("_sl_free", b_sl_free),
    BFN("_sl_find", b_sl_find),
    BFN("_getsubopt", b_getsubopt),
    BFN("_getprogname", b_getprogname),
    BFN("_setprogname", b_setprogname),
    BFN("_atexit_b", b_atexit_b),
    BFN("_panic", b_panic),
    BFN("____runetype", b_runetype),
    BFN("____tolower", b_tolower3),
    BFN("____toupper", b_toupper3),
    BFN("_crypt", b_crypt),
    BFN("_getusershell", b_getusershell),
    BFN("_l64a", b_l64a),
    BFN("_asctime_r", b_asctime_r),
    BFN("_ctime_r", b_ctime_r),
    BFN("_timelocal", b_timelocal),
    BFN("_strptime", b_strptime),
    BFN("_getdate", b_getdate),
    BFN("_wcsftime", b_wcsftime),
    BFN("_imaxabs", b_imaxabs),
    BFN("_lldiv", b_lldiv),
    BFN("_imaxdiv", b_imaxdiv),
    BFN("_memccpy", b_memccpy),
    BFN("_initstate", b_initstate),
    BFN("_setstate", b_setstate),
    BFN("_seed48", b_seed48),
    BFN("_wcsncat", b_wcsncat),
    BFN("_wcspbrk", b_wcspbrk),
    BFN("_wcstok", b_wcstok),
    BFN("_wcstoll", b_wcstoll),
    BFN("_wcstoull", b_wcstoull),
    BFN("_wcstoul", b_wcstoul),
    BFN("_wcstoimax", b_wcstoimax),
    BFN("_wcstoumax", b_wcstoumax),
    BFN("_mbsnrtowcs", b_mbsnrtowcs),
    BFN("_wcsnrtombs", b_wcsnrtombs),
    BFN("_cgetent", b_cgetent),
    BFN("_cgetfirst", b_cgetfirst),
    BFN("_cgetnext", b_cgetnext),
    BFN("_cgetcap", b_cgetcap),
    BFN("_cgetnum", b_cgetnum),
    BFN("_cgetstr", b_cgetstr),
    BFN("_cgetustr", b_cgetustr),
    BFN("_sysctlnametomib", b_sysctlnametomib),
    BFN("_syscall", b_syscall),
};

void bridge_libc_more_register(void)
{
    bridge_register(defs, sizeof(defs) / sizeof(defs[0]));
}
