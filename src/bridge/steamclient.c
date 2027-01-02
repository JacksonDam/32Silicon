#include "bridge.h"
#include "steam_servers.h"
#include "../cpu/cpu.h"
#include "../gmem.h"
#include "../host.h"
#include "../log.h"
#include <dirent.h>
#include <CoreFoundation/CoreFoundation.h>
#include <dlfcn.h>
#include <errno.h>
#include <limits.h>
#include <mach-o/loader.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

enum { STEAMCLIENT_HANDLE = 0x5c1e0000u, SLOTS = 128, MAX_PROXIES = 512 };

struct method {
    const char *name;
    const char *sig;
};

struct descriptor {
    const char *version;
    const struct method *methods;
    unsigned count;
};

#include "steam_interfaces.h"

struct iface {
    char *version;
    const struct descriptor *descriptor;
    uint32_t vtable;
    struct iface *next;
};

struct proxy {
    void *host;
    struct iface *iface;
    uint32_t guest;
};

struct slot_ref {
    struct iface *iface;
    unsigned slot;
};

static pthread_mutex_t lock = PTHREAD_RECURSIVE_MUTEX_INITIALIZER;
static void *host_library;
static char *host_path;
static struct iface *ifaces;
static struct proxy proxies[MAX_PROXIES];
static unsigned proxy_count;
static struct slot_ref *slots_by_id;

static void call_method(struct gcall *c);

static const struct descriptor *describe(const char *version)
{
    for (size_t k = 0; k < sizeof(descriptors) / sizeof(descriptors[0]); ++k) {
        if (!strcmp(descriptors[k].version, version)) return &descriptors[k];
    }
    return NULL;
}

static struct iface *iface_for(const char *version)
{
    for (struct iface *i = ifaces; i; i = i->next) {
        if (!strcmp(i->version, version)) return i;
    }
    struct iface *i = calloc(1, sizeof(*i));
    i->version = strdup(version);
    i->descriptor = describe(version);
    if (i->descriptor && i->descriptor->count > SLOTS) s32_warn("Steam's %s has more than %d functions", version, SLOTS);
    i->vtable = gmalloc(SLOTS * 4);
    if (!slots_by_id) slots_by_id = calloc(STUB_CAPACITY, sizeof(*slots_by_id));
    for (unsigned k = 0; k < SLOTS; ++k) {
        char *label = NULL;
        const char *name = i->descriptor && k < i->descriptor->count ? i->descriptor->methods[k].name : "?";
        if (asprintf(&label, "%s::%s", version, name) < 0) label = strdup(version);
        uint32_t stub = bridge_callback(call_method, label);
        gw32(i->vtable + 4 * k, stub);
        uint32_t id = (stub - STUB_BASE) / STUB_SIZE;
        if (id < STUB_CAPACITY) slots_by_id[id] = (struct slot_ref){i, k};
    }
    i->next = ifaces;
    ifaces = i;
    if (!i->descriptor) s32_debug("steamclient: %s has no method table; calls into it will stop the program", version);
    return i;
}

static uint32_t wrap(void *host, const char *version)
{
    if (!host || !version) return 0;
    pthread_mutex_lock(&lock);
    uint32_t guest = 0;
    for (unsigned k = 0; k < proxy_count && !guest; ++k) {
        if (proxies[k].host == host && !strcmp(proxies[k].iface->version, version)) guest = proxies[k].guest;
    }
    if (!guest && proxy_count < MAX_PROXIES) {
        struct proxy *p = &proxies[proxy_count];
        p->host = host;
        p->iface = iface_for(version);
        p->guest = gmalloc(8);
        gw32(p->guest, p->iface->vtable);
        gw32(p->guest + 4, proxy_count);
        guest = p->guest;
        ++proxy_count;
        s32_debug("steamclient: %s at 0x%08x", version, guest);
    }
    pthread_mutex_unlock(&lock);
    return guest;
}

static uint32_t guest_string(const char *text)
{
    static uint32_t ring[64];
    static unsigned next;
    if (!text) return 0;
    pthread_mutex_lock(&lock);
    unsigned k = next++ % 64;
    if (ring[k]) gfree(ring[k]);
    ring[k] = gstrdup(text);
    uint32_t result = ring[k];
    pthread_mutex_unlock(&lock);
    return result;
}

typedef uint64_t (*int_method)(void *, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                               uint64_t, double, double, double, double);
typedef double (*float_method)(void *, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, double,
                               double, double, double);

struct analog_data {
    uint64_t words[2];
};

struct motion_data {
    uint32_t words[10];
};

struct ip_address {
    uint32_t words[5];
};

#pragma pack(push, 4)
struct string_array {
    const char **strings;
    int32_t count;
};
#pragma pack(pop)

typedef struct analog_data (*analog_method)(void *, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                                            uint64_t, double, double, double, double);
typedef struct ip_address (*address_method)(void *);
typedef struct motion_data (*motion_method)(void *, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                                            uint64_t, double, double, double, double);

static double float_in_double(float value)
{
    uint32_t bits;
    memcpy(&bits, &value, 4);
    uint64_t wide = bits;
    double result;
    memcpy(&result, &wide, 8);
    return result;
}

static float float_from_double(double value)
{
    uint64_t wide;
    memcpy(&wide, &value, 8);
    uint32_t bits = (uint32_t)wide;
    float result;
    memcpy(&result, &bits, 4);
    return result;
}

static const char *remote_dir(void)
{
    static const char *dir;
    static int checked;
    if (!checked) {
        checked = 1;
        dir = getenv("S32_STEAM_REMOTE_DIR");
        if (dir && !*dir) dir = NULL;
    }
    return dir;
}

static int remote_path(const char *name, char *out, size_t size)
{
    if (!name || !*name || name[0] == '/' || strstr(name, "..")) return 0;
    return snprintf(out, size, "%s/%s", remote_dir(), name) < (int)size;
}

static void make_parents(char *path)
{
    for (char *p = strchr(path + 1, '/'); p; p = strchr(p + 1, '/')) {
        *p = 0;
        mkdir(path, 0755);
        *p = '/';
    }
}

static char **remote_names;
static uint32_t *remote_sizes;
static int remote_count;

static void list_remote(const char *dir, const char *prefix)
{
    DIR *d = opendir(dir);
    if (!d) return;
    for (struct dirent *e; (e = readdir(d));) {
        if (e->d_name[0] == '.') continue;
        char path[2048], name[1024];
        snprintf(path, sizeof(path), "%s/%s", dir, e->d_name);
        snprintf(name, sizeof(name), "%s%s", prefix, e->d_name);
        struct stat st;
        if (stat(path, &st)) continue;
        if (S_ISDIR(st.st_mode)) {
            strlcat(name, "/", sizeof(name));
            list_remote(path, name);
            continue;
        }
        remote_names = realloc(remote_names, sizeof(*remote_names) * (size_t)(remote_count + 1));
        remote_sizes = realloc(remote_sizes, sizeof(*remote_sizes) * (size_t)(remote_count + 1));
        remote_names[remote_count] = strdup(name);
        remote_sizes[remote_count++] = (uint32_t)st.st_size;
    }
    closedir(d);
}

static int remote_storage(struct gcall *c, const char *method, const char *sig, const uint64_t *x)
{
    char path[2048];
    const char *name = (const char *)(uintptr_t)x[0];
    struct stat st;
    uint64_t r = 0;
    if (!strcmp(method, "FileWrite")) {
        if (remote_path(name, path, sizeof(path))) {
            make_parents(path);
            FILE *f = fopen(path, "wb");
            if (f) {
                r = fwrite((const void *)(uintptr_t)x[1], 1, (size_t)(uint32_t)x[2], f) == (size_t)(uint32_t)x[2];
                r &= fclose(f) == 0;
            }
        }
    } else if (!strcmp(method, "FileRead")) {
        FILE *f = remote_path(name, path, sizeof(path)) ? fopen(path, "rb") : NULL;
        if (f) {
            r = fread((void *)(uintptr_t)x[1], 1, (size_t)(uint32_t)x[2], f);
            fclose(f);
        }
    } else if (!strcmp(method, "FileDelete")) {
        r = remote_path(name, path, sizeof(path)) && !unlink(path);
    } else if (!strcmp(method, "FileExists") || !strcmp(method, "FilePersisted")) {
        r = remote_path(name, path, sizeof(path)) && !stat(path, &st);
    } else if (!strcmp(method, "GetFileSize")) {
        r = remote_path(name, path, sizeof(path)) && !stat(path, &st) ? (uint64_t)st.st_size : 0;
    } else if (!strcmp(method, "GetFileTimestamp")) {
        r = remote_path(name, path, sizeof(path)) && !stat(path, &st) ? (uint64_t)st.st_mtime : 0;
    } else if (!strcmp(method, "GetFileCount")) {
        for (int k = 0; k < remote_count; ++k) free(remote_names[k]);
        remote_count = 0;
        list_remote(remote_dir(), "");
        r = (uint64_t)remote_count;
    } else if (!strcmp(method, "GetFileNameAndSize")) {
        int index = (int)(uint32_t)x[0];
        uint32_t *size = (uint32_t *)(uintptr_t)x[1];
        if (index >= 0 && index < remote_count) {
            if (size) *size = remote_sizes[index];
            R32(c, guest_string(remote_names[index]));
        } else {
            if (size) *size = 0;
            R32(c, guest_string(""));
        }
        return 1;
    } else if (!strcmp(method, "GetQuota")) {
        if (x[0]) *(uint32_t *)(uintptr_t)x[0] = 100u << 20;
        if (x[1]) *(uint32_t *)(uintptr_t)x[1] = 100u << 20;
        r = 1;
    } else if (!strcmp(method, "IsCloudEnabledForAccount") || !strcmp(method, "IsCloudEnabledForApp") ||
               !strcmp(method, "FileForget")) {
        r = 1;
    }
    switch (sig[0]) {
    case 'q': R64(c, r); break;
    case 'b': R32(c, (uint32_t)(r & 0xff)); break;
    default: R32(c, (uint32_t)r); break;
    }
    return 1;
}

/* What would change the player's statistics, achievements or scores: a test run says it did, and gives no call to wait for */
static int keep_stats(struct gcall *c, const struct method *m)
{
    static const char *const changes[] = {"SetStat", "UpdateAvgRateStat", "SetAchievement", "SetGroupAchievement", "ClearAchievement", "ClearGroupAchievement",
                                          "IndicateAchievementProgress", "StoreStats", "ResetAllStats", "UploadLeaderboardScore", "AttachLeaderboardUGC",
                                          "SetUserStat", "UpdateUserAvgRateStat", "SetUserAchievement", "ClearUserAchievement", "StoreUserStats"};
    for (unsigned k = 0; k < sizeof(changes) / sizeof(changes[0]); ++k) {
        if (strcmp(m->name, changes[k])) continue;
        R64(c, m->sig[0] == 'b');
        return 1;
    }
    return 0;
}

/* A leaderboard that is not there is looked for, not made. */
static unsigned without_making(const struct descriptor *d, unsigned slot)
{
    if (strcmp(d->methods[slot].name, "FindOrCreateLeaderboard")) return slot;
    for (unsigned k = 0; k < d->count; ++k)
        if (d->methods[k].name && !strcmp(d->methods[k].name, "FindLeaderboard")) return k;
    return slot;
}

static uint64_t host_strings(uint32_t guest, struct string_array *out)
{
    *out = (struct string_array){0};
    if (!guest) return 0;
    uint32_t list = gr32(guest), count = gr32(guest + 4);
    if (list && count && count < 65536) {
        out->strings = calloc(count, sizeof(*out->strings));
        out->count = (int32_t)count;
        for (uint32_t k = 0; k < count; ++k) out->strings[k] = gp(gr32(list + 4 * k));
    }
    return (uintptr_t)out;
}

/* Every answer comes from another process. Team Fortress 2 has the same names filtered several times in each frame, and
   Left 4 Dead 2 asks for the same six handles. */
enum { KNOWN = 64, KNOWN_WAYS = 4, KNOWN_TEXT = 256, KNOWN_NS = 2000000000 };

static struct known {
    void *host;
    const char *method;
    uint64_t context, author, at, result;
    uint32_t size;
    char in[KNOWN_TEXT], out[KNOWN_TEXT];
} known[KNOWN];

static pthread_mutex_t known_lock = PTHREAD_MUTEX_INITIALIZER;

/* the entry with the answer, or the oldest one of those it may take */
static struct known *known_slot(const struct known *want, int *found)
{
    uint32_t h = 2166136261u ^ (uint32_t)want->author;
    for (const char *t = want->in; *t; ++t) h = (h ^ (uint8_t)*t) * 16777619u;
    struct known *set = &known[(h ^ h >> 15) % (KNOWN / KNOWN_WAYS) * KNOWN_WAYS], *oldest = set;
    for (struct known *k = set; k < set + KNOWN_WAYS; ++k) {
        *found = k->at && k->host == want->host && k->method == want->method && k->context == want->context &&
                 k->author == want->author && k->size == want->size && !strcmp(k->in, want->in);
        if (*found) return k;
        if (k->at < oldest->at) oldest = k;
    }
    return oldest;
}

/* Whether the answer to this call can be remembered; want then says which call it is. */
static int can_know(void *host, const struct method *m, const uint64_t *x, struct known *want)
{
    int filter = !strcmp(m->sig, "iiqspi") && !strcmp(m->name, "FilterText");
    if (!filter && (strcmp(m->sig, "qs") || (strcmp(m->name, "GetDigitalActionHandle") && strcmp(m->name, "GetAnalogActionHandle") &&
                                             strcmp(m->name, "GetActionSetHandle"))))
        return 0;
    const char *text = (const char *)(uintptr_t)x[filter ? 2 : 0];
    if (!text || (filter && (!x[3] || !x[4])) || strnlen(text, KNOWN_TEXT) == KNOWN_TEXT) return 0;
    want->host = host;
    want->method = m->name;
    want->context = filter ? x[0] : 0;
    want->author = filter ? x[1] : 0;
    want->size = filter ? (uint32_t)x[4] : 0;
    strlcpy(want->in, text, KNOWN_TEXT);
    return 1;
}

static int is_known(const struct known *want, char *out, uint64_t *result)
{
    int found;
    pthread_mutex_lock(&known_lock);
    const struct known *k = known_slot(want, &found);
    found = found && clock_gettime_nsec_np(CLOCK_UPTIME_RAW) - k->at < KNOWN_NS;
    if (found) {
        if (k->size) strlcpy(out, k->out, k->size);
        *result = k->result;
    }
    pthread_mutex_unlock(&known_lock);
    return found;
}

static void learn(struct known *want, const char *out, uint64_t result)
{
    int found;
    if (want->size) {
        size_t length = strnlen(out, want->size);
        if (length >= KNOWN_TEXT || length == want->size) return;
        memcpy(want->out, out, length + 1);
    }
    want->result = result;
    want->at = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    pthread_mutex_lock(&known_lock);
    *known_slot(want, &found) = *want;
    pthread_mutex_unlock(&known_lock);
}

static void call_method(struct gcall *c)
{
    struct slot_ref ref = c->id < STUB_CAPACITY && slots_by_id ? slots_by_id[c->id] : (struct slot_ref){0};
    const struct descriptor *d = ref.iface ? ref.iface->descriptor : NULL;
    const char *sig = d && ref.slot < d->count ? d->methods[ref.slot].sig : NULL;
    unsigned hidden = sig && strchr("AMP", sig[0]);
    uint32_t self = A(c, hidden);
    uint32_t index = self ? gr32(self + 4) : MAX_PROXIES;
    if (!ref.iface || index >= proxy_count || proxies[index].guest != self) {
        s32_fatal("steamclient: %s called on an object that is not a Steam interface (0x%08x)",
                  bridge_current_name(c), self);
    }
    if (!sig || strchr(sig, 'x')) {
        static char warned[STUB_CAPACITY / 8];
        if (c->id < STUB_CAPACITY && !(warned[c->id / 8] & (1 << (c->id % 8)))) {
            warned[c->id / 8] |= (char)(1 << (c->id % 8));
            s32_warn("steamclient: %s method %u (%s) is not bridged; it reports failure", ref.iface->version, ref.slot,
                     sig ? d->methods[ref.slot].name : "unknown");
        }
        R64(c, 0);
        return;
    }
    uint64_t x[9] = {0};
    double f[4] = {0};
    struct string_array lists[2] = {{0}};
    const void *filters = NULL;
    unsigned nlists = 0;
    const char *text = NULL;
    uint32_t text_out = 0;
    unsigned nx = 0, nf = 0, at = 1 + hidden;
    const char *version = NULL;
    for (const char *t = sig + 1; *t; ++t) {
        if (nx >= 9 || nf >= 4 || nlists >= 2) s32_fatal("steamclient: %s takes too many arguments", bridge_current_name(c));
        switch (*t) {
        case 'i': x[nx++] = A(c, at++); break;
        case 'h': x[nx++] = A(c, at++) & 0xffff; break;
        case 'b': x[nx++] = A(c, at++) & 0xff; break;
        case 'q': x[nx++] = (uint64_t)AQ(c, at); at += 2; break;
        case 's': version = gp(A(c, at)); x[nx++] = (uintptr_t)version; ++at; break;
        case 'p': x[nx++] = (uintptr_t)gp(A(c, at++)); break;
        case 'n': ++at; x[nx++] = 0; break;
        case 't': x[nx++] = host_strings(A(c, at++), &lists[nlists]); ++nlists; break;
        case 'o':
            text_out = A(c, at++);
            x[nx++] = text_out ? (uintptr_t)&text : 0;
            break;
        case 'r': x[nx++] = (uintptr_t)s32_steam_request_host(A(c, at++)); break;
        case 'k':
            filters = A(c, at) ? gp(gr32(A(c, at))) : NULL;
            x[nx++] = A(c, at) ? (uintptr_t)&filters : 0;
            for (uint32_t k = 0; s32_verbose > 1 && filters && k < A(c, at + 1) && k < 16; ++k)
                s32_debug("steamclient: server filter %s = %s", (const char *)filters + k * 512, (const char *)filters + k * 512 + 256);
            ++at;
            break;
        case 'l': case 'm': case 'g': case 'y': case 'u': x[nx++] = (uintptr_t)s32_steam_response(A(c, at++), *t); break;
        case 'f': f[nf++] = float_in_double(AF(c, at++)); break;
        case 'd': f[nf++] = AD(c, at); at += 2; break;
        default: s32_fatal("steamclient: bad signature %s", sig);
        }
    }
    if (remote_dir() && !strncmp(ref.iface->version, "STEAMREMOTESTORAGE", 18) &&
        remote_storage(c, d->methods[ref.slot].name, sig, x))
        return;
    unsigned slot = ref.slot;
    if (remote_dir() && (!strncmp(ref.iface->version, "STEAMUSERSTATS", 14) || !strncmp(ref.iface->version, "SteamGameServerStats", 20))) {
        if (keep_stats(c, &d->methods[slot])) return;
        slot = without_making(d, slot);
    }
    void *host = proxies[index].host;
    void *fn = (*(void ***)host)[slot];
    if (sig[0] == 'f' || sig[0] == 'd') {
        double r = ((float_method)fn)(host, x[0], x[1], x[2], x[3], x[4], x[5], x[6], f[0], f[1], f[2], f[3]);
        RD(c, sig[0] == 'f' ? (double)float_from_double(r) : r);
        return;
    }
    if (hidden) {
        uint32_t out = A(c, 0);
        if (sig[0] == 'A') {
            struct analog_data r =
                ((analog_method)fn)(host, x[0], x[1], x[2], x[3], x[4], x[5], x[6], f[0], f[1], f[2], f[3]);
            if (out) memcpy(g2h(out), &r, sizeof(r));
        } else if (sig[0] == 'P') {
            struct ip_address r = ((address_method)fn)(host);
            if (out) memcpy(g2h(out), &r, sizeof(r));
        } else {
            struct motion_data r =
                ((motion_method)fn)(host, x[0], x[1], x[2], x[3], x[4], x[5], x[6], f[0], f[1], f[2], f[3]);
            if (out) memcpy(g2h(out), &r, sizeof(r));
        }
        c->pop = 4;
        R32(c, out);
        return;
    }
    struct known want = {0};
    int keep = can_know(host, &d->methods[ref.slot], x, &want);
    uint64_t r;
    if (keep && is_known(&want, (char *)(uintptr_t)x[3], &r)) {
        if (sig[0] == 'q') R64(c, r);
        else R32(c, (uint32_t)r);
        return;
    }
    r = ((int_method)fn)(host, x[0], x[1], x[2], x[3], x[4], x[5], x[6], x[7], x[8], f[0], f[1], f[2], f[3]);
    if (keep) learn(&want, (const char *)(uintptr_t)x[3], r);
    for (unsigned k = 0; k < nlists; ++k) free(lists[k].strings);
    if (text_out) gw32(text_out, guest_string(text));
    if (s32_verbose > 1)
        s32_debug("steamclient: %s(%llx, %llx, %llx%s%s) -> %llx", bridge_current_name(c), (unsigned long long)x[0],
                  (unsigned long long)x[1], (unsigned long long)x[2], version ? ", " : "", version ? version : "",
                  (unsigned long long)r);
    if (!strcmp(d->methods[ref.slot].name, "ReleaseRequest")) s32_steam_request_released(A(c, 1));
    switch (sig[0]) {
    case 'v': R32(c, 0); break;
    case 'H': R32(c, s32_steam_request((void *)(uintptr_t)r)); break;
    case 'D': R32(c, s32_steam_server_details((const void *)(uintptr_t)r, A(c, 1), A(c, 2))); break;
    case 'b': R32(c, (uint32_t)(r & 0xff)); break;
    case 'h': R32(c, (uint32_t)(r & 0xffff)); break;
    case 'q': R64(c, r); break;
    case 'I': R32(c, wrap((void *)(uintptr_t)r, version)); break;
    case 'S': R32(c, guest_string((const char *)(uintptr_t)r)); break;
    default: R32(c, (uint32_t)r); break;
    }
}

static void *host_symbol(const char *name)
{
    return host_library ? dlsym(host_library, name) : NULL;
}

/* A program that is linked to the library names no folder. Steam passes its folder on in DYLD_LIBRARY_PATH. */
static void open_steam(void)
{
    char path[PATH_MAX];
    const char *folders = getenv("DYLD_LIBRARY_PATH"), *home = getenv("HOME");
    for (size_t length; folders && *folders; folders += length + (folders[length] == ':')) {
        length = strcspn(folders, ":");
        snprintf(path, sizeof(path), "%.*s/steamclient.dylib", (int)length, folders);
        if (length && access(path, R_OK) == 0 && s32_steamclient_open(path)) return;
    }
    snprintf(path, sizeof(path), "%s/Library/Application Support/Steam/Steam.AppBundle/Steam/Contents/MacOS/steamclient.dylib", home ? home : "");
    s32_steamclient_open(path);
}

static void b_create_interface(struct gcall *c)
{
    const char *version = AS(c, 0);
    if (!host_library) open_steam();
    void *(*create)(const char *, int *) = (void *(*)(const char *, int *))host_symbol("CreateInterface");
    int status = 0;
    void *host = create && version ? create(version, &status) : NULL;
    uint32_t guest = host ? wrap(host, version) : 0;
    s32_debug("steamclient: CreateInterface(%s) -> 0x%08x", version ? version : "?", guest);
    if (A(c, 1)) gw32(A(c, 1), guest ? 0 : 1);
    R32(c, guest);
}

struct callback_buffer {
    uint32_t guest;
    uint32_t size;
};

static _Thread_local struct callback_buffer last_callback;

/* The messages of Steam's web browser carry pointers. u is 32 bits, b a bool, s text, p a picture whose width and
   height are the next two fields. */
static const struct {
    int32_t id;
    const char *fields;
} pointer_messages[] = {
    {4502, "upuuuuuuuuuu"}, {4503, "usssb"}, {4505, "ussbsb"}, {4506, "uss"}, {4507, "us"},
    {4508, "us"}, {4513, "uuusbb"}, {4514, "us"}, {4515, "us"}, {4516, "uss"},
    {4521, "usuuuuu"}, {4523, "us"}, {4524, "us"}, {4525, "us"},
};

static uint32_t pointer_length(const unsigned char *message, size_t at, char kind, const char *text)
{
    if (!text) return 0;
    if (kind == 's') return (uint32_t)strlen(text) + 1;
    uint32_t area[2];
    memcpy(area, message + at + sizeof(text), sizeof(area));
    uint64_t bytes = (uint64_t)area[0] * area[1] * 4;
    return bytes < 1u << 28 ? (uint32_t)bytes : 0;
}

/* Writes the 32-bit form of a message at guest, or only counts its bytes. */
static uint32_t convert_message(const char *fields, const unsigned char *message, size_t size, uint32_t guest,
                                uint32_t *length)
{
    uint32_t fixed = 0;
    if (guest) convert_message(fields, message, size, 0, &fixed);
    size_t from = 0;
    uint32_t to = 0, extra = fixed;
    for (const char *f = fields; *f; ++f) {
        size_t width = *f == 'b' ? 1 : *f == 'u' ? 4 : sizeof(void *);
        if (*f != 'b') from = (from + 3) & ~(size_t)3, to = (to + 3) & ~3u;
        if (from + width > size) break;
        if (*f == 'b' || *f == 'u') {
            if (guest) memcpy(g2h(guest + to), message + from, width);
        } else {
            const char *data;
            memcpy(&data, message + from, sizeof(data));
            uint32_t bytes = pointer_length(message, from, *f, data);
            if (guest) {
                gw32(guest + to, bytes ? guest + extra : 0);
                if (bytes) memcpy(g2h(guest + extra), data, bytes);
            }
            extra += bytes;
        }
        from += width;
        to += *f == 'b' ? 1 : 4;
    }
    *length = (to + 3) & ~3u;
    return *length + extra - fixed;
}

static void b_get_callback(struct gcall *c)
{
    int (*get)(int, void *) = (int (*)(int, void *))host_symbol("Steam_BGetCallback");
    unsigned char message[32] = {0};
    if (!get || !get((int)A(c, 0), message)) {
        R32(c, 0);
        return;
    }
    int32_t user, id, size;
    void *param;
    memcpy(&user, message, 4);
    memcpy(&id, message + 4, 4);
    memcpy(&param, message + 8, sizeof(param));
    memcpy(&size, message + 8 + sizeof(param), 4);
    if (last_callback.guest) gfree(last_callback.guest);
    const char *fields = NULL;
    for (size_t k = 0; k < sizeof(pointer_messages) / sizeof(pointer_messages[0]); ++k)
        if (pointer_messages[k].id == id) fields = pointer_messages[k].fields;
    if (fields && param && size > 0) {
        uint32_t length, total = convert_message(fields, param, (size_t)size, 0, &length);
        last_callback.guest = gcalloc(1, total);
        if (last_callback.guest) convert_message(fields, param, (size_t)size, last_callback.guest, &length);
        size = (int32_t)length;
    } else {
        last_callback.guest = size > 0 ? gmalloc((size_t)size) : 0;
        if (last_callback.guest && param) memcpy(g2h(last_callback.guest), param, (size_t)size);
    }
    last_callback.size = size > 0 ? (uint32_t)size : 0;
    uint32_t out = A(c, 1);
    gw32(out, (uint32_t)user);
    gw32(out + 4, (uint32_t)id);
    gw32(out + 8, last_callback.guest);
    gw32(out + 12, (uint32_t)size);
    R32(c, 1);
}

static void b_free_last_callback(struct gcall *c)
{
    int (*release)(int) = (int (*)(int))host_symbol("Steam_FreeLastCallback");
    if (last_callback.guest) gfree(last_callback.guest);
    last_callback = (struct callback_buffer){0};
    R32(c, release ? (uint32_t)(release((int)A(c, 0)) & 0xff) : 0);
}

static void b_get_api_call_result(struct gcall *c)
{
    int (*result)(int, uint64_t, void *, int, int, int *) =
        (int (*)(int, uint64_t, void *, int, int, int *))host_symbol("Steam_GetAPICallResult");
    int failed = 0;
    int r = result ? result((int)A(c, 0), (uint64_t)AQ(c, 1), gp(A(c, 3)), (int)A(c, 4), (int)A(c, 5), &failed) : 0;
    if (A(c, 6)) gw8(A(c, 6), failed ? 1 : 0);
    R32(c, (uint32_t)(r & 0xff));
}

static void b_release_thread_memory(struct gcall *c)
{
    void (*release)(int) = (void (*)(int))host_symbol("Steam_ReleaseThreadLocalMemory");
    if (release) release((int)(A(c, 0) & 0xff));
    R32(c, 0);
}

static void b_is_known_interface(struct gcall *c)
{
    int (*known)(const char *) = (int (*)(const char *))host_symbol("Steam_IsKnownInterface");
    R32(c, known && AS(c, 0) ? (uint32_t)(known(AS(c, 0)) & 0xff) : 0);
}

static void b_notify_missing_interface(struct gcall *c)
{
    void (*notify)(int, const char *) = (void (*)(int, const char *))host_symbol("Steam_NotifyMissingInterface");
    if (notify && AS(c, 1)) notify((int)A(c, 0), AS(c, 1));
    R32(c, 0);
}

static void b_breakpad(struct gcall *c) { R32(c, 0); }

static void b_unknown_export(struct gcall *c)
{
    s32_fatal("steamclient: %s is not bridged yet (called from 0x%08x)", bridge_current_name(c), c->ret);
}

static const struct {
    const char *name;
    bridge_fn fn;
} exports[] = {
    {"CreateInterface", b_create_interface},
    {"Steam_BGetCallback", b_get_callback},
    {"Steam_FreeLastCallback", b_free_last_callback},
    {"Steam_GetAPICallResult", b_get_api_call_result},
    {"Steam_ReleaseThreadLocalMemory", b_release_thread_memory},
    {"Steam_IsKnownInterface", b_is_known_interface},
    {"Steam_NotifyMissingInterface", b_notify_missing_interface},
    {"Breakpad_SteamMiniDumpInit", b_breakpad},
    {"Breakpad_SteamSetAppID", b_breakpad},
    {"Breakpad_SteamSetSteamID", b_breakpad},
    {"Breakpad_SteamWriteMiniDumpSetComment", b_breakpad},
    {"Breakpad_SteamWriteMiniDumpUsingExceptionInfoWithBuildId", b_breakpad},
};

static void keep_preferences(void) { CFPreferencesAppSynchronize(kCFPreferencesCurrentApplication); }

uint32_t s32_steamclient_open(const char *path)
{
    const char *name = strrchr(path, '/');
    if (!name || strcmp(name + 1, "steamclient.dylib")) return 0;
    pthread_mutex_lock(&lock);
    if (!host_library) {
        host_library = dlopen(path, RTLD_NOW | RTLD_LOCAL);
        if (!host_library) s32_warn("steamclient: could not load %s: %s", path, dlerror());
        else {
            host_path = strdup(path);
            s32_leave_early();
            s32_at_exit(keep_preferences);
            s32_debug("steamclient: bridging %s", path);
        }
    }
    pthread_mutex_unlock(&lock);
    return host_library ? STEAMCLIENT_HANDLE : 0;
}

int s32_steamclient_handle(uint32_t handle) { return handle == STEAMCLIENT_HANDLE; }

static uint32_t stubs[sizeof(exports) / sizeof(exports[0])];

int s32_steamclient_dladdr(uint32_t address, uint32_t *fname, uint32_t *fbase, uint32_t *sname, uint32_t *saddr)
{
    static uint32_t name_cell, header;
    int found = -1;
    pthread_mutex_lock(&lock);
    for (size_t k = 0; k < sizeof(exports) / sizeof(exports[0]); ++k) {
        if (stubs[k] && address >= stubs[k] && address < stubs[k] + STUB_SIZE) found = (int)k;
    }
    if (found < 0 && address >= STUB_BASE && address < STUB_END && slots_by_id &&
        slots_by_id[(address - STUB_BASE) / STUB_SIZE].iface)
        found = (int)(sizeof(exports) / sizeof(exports[0]));
    if (found < 0 || !host_path) {
        pthread_mutex_unlock(&lock);
        return 0;
    }
    if (!name_cell) name_cell = gstrdup(host_path);
    if (!header) {
        header = gcalloc(1, GMEM_PAGE);
        gw32(header, MH_MAGIC);
        gw32(header + 4, 7);
        gw32(header + 8, 3);
        gw32(header + 12, MH_DYLIB);
    }
    *fname = name_cell;
    *fbase = header;
    if ((size_t)found < sizeof(exports) / sizeof(exports[0])) {
        *sname = gstrdup(exports[found].name);
        *saddr = stubs[found];
    }
    pthread_mutex_unlock(&lock);
    return 1;
}

uint32_t s32_steamclient_symbol(const char *name)
{
    pthread_mutex_lock(&lock);
    uint32_t address = 0;
    for (size_t k = 0; k < sizeof(exports) / sizeof(exports[0]) && !address; ++k) {
        if (strcmp(exports[k].name, name)) continue;
        if (!stubs[k]) stubs[k] = bridge_callback(exports[k].fn, exports[k].name);
        address = stubs[k];
    }
    if (!address && host_symbol(name)) address = bridge_callback(b_unknown_export, strdup(name));
    pthread_mutex_unlock(&lock);
    return address;
}
