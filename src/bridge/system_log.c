/* asl, the message log: lines go to the files a program names, and searches find what it sent itself */
#include "bridge.h"
#include "format.h"
#include "handles.h"
#include "../loader/loader.h"
#include "../log.h"

#include <pthread.h>
#include <regex.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

enum { MESSAGE_MAGIC = 0x61736c6d, CLIENT_MAGIC = 0x61736c63, RESPONSE_MAGIC = 0x61736c72, KEPT = 512, FILES = 32 };
enum { OPT_STDERR = 1, OP_MASK = 7, OP_CASEFOLD = 0x10, OP_PREFIX = 0x20, OP_SUFFIX = 0x40, OP_NUMERIC = 0x80, OP_REGEX = 0x100 };

struct attribute {
    uint32_t key, value, op;
};

enum { TYPE_MESSAGE, TYPE_QUERY, TYPE_LIST, TYPE_CLIENT = 5 };

struct message {
    uint32_t magic, count, type, more_owners;
    struct attribute *attributes;
};

struct client {
    uint32_t magic, options, more_owners;
    char *sender, *facility;
    int filter;
    int files[FILES], file_count;
};

struct response {
    uint32_t magic, count, next, more_owners;
    uint32_t *messages;
};

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static struct message *kept[KEPT];
static uint64_t sent_count;

static void *object(uint32_t handle, uint32_t magic)
{
    uint32_t *p = handle && handle_is(handle) ? handle_host(handle) : NULL;
    return p && *p == magic ? p : NULL;
}

static struct message *message_at(uint32_t handle) { return object(handle, MESSAGE_MAGIC); }

static struct message *new_message(void)
{
    struct message *m = calloc(1, sizeof(*m));
    m->magic = MESSAGE_MAGIC;
    return m;
}

static void free_message(struct message *m)
{
    for (uint32_t k = 0; k < m->count; ++k) {
        gfree(m->attributes[k].key);
        if (m->attributes[k].value) gfree(m->attributes[k].value);
    }
    free(m->attributes);
    m->magic = 0;
    free(m);
}

static struct attribute *find(const struct message *m, const char *key)
{
    for (uint32_t k = 0; m && k < m->count; ++k)
        if (!strcmp(g2h(m->attributes[k].key), key)) return &m->attributes[k];
    return NULL;
}

static const char *value_of(const struct message *m, const char *key)
{
    struct attribute *a = find(m, key);
    return a ? gp(a->value) : NULL;
}

static void set(struct message *m, const char *key, const char *value, uint32_t op)
{
    struct attribute *a = find(m, key);
    uint32_t copy = value ? gstrdup(value) : 0;
    if (a) {
        if (a->value) gfree(a->value);
    } else {
        m->attributes = realloc(m->attributes, (m->count + 1) * sizeof(*a));
        a = &m->attributes[m->count++];
        a->key = gstrdup(key);
    }
    a->value = copy;
    a->op = op;
}

static void release_message(uint32_t handle)
{
    struct message *m = message_at(handle);
    if (!m || m->more_owners--) return;
    handle_drop(handle);
    free_message(m);
}

static struct response *list_at(uint32_t handle) { return object(handle, RESPONSE_MAGIC); }

static void release_list(uint32_t handle)
{
    struct response *r = list_at(handle);
    if (!r || r->more_owners--) return;
    handle_drop(handle);
    for (uint32_t k = 0; k < r->count; ++k) release_message(r->messages[k]);
    r->magic = 0;
    free(r->messages);
    free(r);
}

BRIDGE(b_asl_new)
{
    if (A(c, 0) == TYPE_LIST) {
        struct response *r = calloc(1, sizeof(*r));
        r->magic = RESPONSE_MAGIC;
        R32(c, handle_for_opaque(r));
        return;
    }
    struct message *m = new_message();
    m->type = A(c, 0);
    R32(c, handle_for_opaque(m));
}

BRIDGE(b_asl_free) { release_message(A(c, 0)); }

static void set_from(struct gcall *c, uint32_t op)
{
    struct message *m = message_at(A(c, 0));
    if (m && A(c, 1)) set(m, AS(c, 1), AS(c, 2), op);
    R32(c, m && A(c, 1) ? 0 : (uint32_t)-1);
}

BRIDGE(b_asl_set) { set_from(c, 0); }
BRIDGE(b_asl_set_query) { set_from(c, A(c, 3)); }

BRIDGE(b_asl_unset)
{
    struct message *m = message_at(A(c, 0));
    struct attribute *a = m && A(c, 1) ? find(m, AS(c, 1)) : NULL;
    if (a) {
        gfree(a->key);
        if (a->value) gfree(a->value);
        memmove(a, a + 1, (size_t)(m->attributes + --m->count - a) * sizeof(*a));
    }
    R32(c, m && A(c, 1) ? 0 : (uint32_t)-1);
}

BRIDGE(b_asl_get)
{
    struct attribute *a = A(c, 1) ? find(message_at(A(c, 0)), AS(c, 1)) : NULL;
    R32(c, a ? a->value : 0);
}

BRIDGE(b_asl_key)
{
    struct message *m = message_at(A(c, 0));
    R32(c, m && A(c, 1) < m->count ? m->attributes[A(c, 1)].key : 0);
}

BRIDGE(b_asl_open)
{
    struct client *a = calloc(1, sizeof(*a));
    a->magic = CLIENT_MAGIC;
    a->options = A(c, 2);
    a->filter = 0x3f;
    if (A(c, 0)) a->sender = strdup(AS(c, 0));
    a->facility = strdup(A(c, 1) ? AS(c, 1) : "user");
    if (a->options & OPT_STDERR) a->files[a->file_count++] = STDERR_FILENO;
    R32(c, handle_for_opaque(a));
}

BRIDGE(b_asl_close)
{
    struct client *a = object(A(c, 0), CLIENT_MAGIC);
    if (!a || a->more_owners--) return;
    handle_drop(A(c, 0));
    a->magic = 0;
    free(a->sender);
    free(a->facility);
    free(a);
}

BRIDGE(b_asl_add_log_file)
{
    struct client *a = object(A(c, 0), CLIENT_MAGIC);
    int known = 0;
    for (int k = 0; a && k < a->file_count; ++k) known |= a->files[k] == (int)A(c, 1);
    int room = a && (known || a->file_count < FILES);
    if (room && !known) a->files[a->file_count++] = (int)A(c, 1);
    R32(c, room ? 0 : (uint32_t)-1);
}

BRIDGE(b_asl_remove_log_file)
{
    struct client *a = object(A(c, 0), CLIENT_MAGIC);
    for (int k = 0; a && k < a->file_count; ++k)
        if (a->files[k] == (int)A(c, 1)) a->files[k--] = a->files[--a->file_count];
    R32(c, a ? 0 : (uint32_t)-1);
}

BRIDGE(b_asl_set_filter)
{
    struct client *a = object(A(c, 0), CLIENT_MAGIC);
    int old = a ? a->filter : 0;
    if (a) a->filter = (int)A(c, 1);
    R32(c, (uint32_t)old);
}

static void write_line(int file, const char *start, const char *text)
{
    struct s32_buffer line;
    s32_buffer_init(&line);
    s32_buffer_append(&line, start, strlen(start));
    size_t length = strlen(text);
    while (length && text[length - 1] == '\n') --length;
    for (size_t k = 0; k < length; ++k) {
        if (text[k] == '\n' || text[k] == '\r') s32_buffer_append(&line, "\n\t", 2);
        else s32_buffer_append(&line, text + k, 1);
    }
    s32_buffer_append(&line, "\n", 1);
    (void)!write(file, line.data, line.length);
    s32_buffer_free(&line);
}

static void post(const struct client *a, const struct message *from, int level, const char *text)
{
    static const char *const names[] = {"Emergency", "Alert", "Critical", "Error", "Warning", "Notice", "Info", "Debug"};
    const char *own_level = value_of(from, "Level"), *sender = value_of(from, "Sender");
    if (own_level) level = atoi(own_level);
    level = level < 0 ? 0 : level > 7 ? 7 : level;
    const char *path = loader_process.executable_path ? loader_process.executable_path : "", *slash = strrchr(path, '/');
    if (!sender) sender = a && a->sender ? a->sender : slash ? slash + 1 : path;
    char host[256] = "localhost", date[32], start[1024], number[32];
    gethostname(host, sizeof(host));
    struct timeval now;
    struct tm local;
    gettimeofday(&now, NULL);
    localtime_r(&now.tv_sec, &local);
    strftime(date, sizeof(date), "%b %e %H:%M:%S", &local);
    snprintf(start, sizeof(start), "%s %s %s[%d] <%s>: ", date, host, sender, getpid(), names[level]);
    for (int k = 0; a && k < a->file_count; ++k) write_line(a->files[k], start, text);
    if (a && a->filter && !(a->filter & 1 << level)) return;
    s32_debug("log: %s <%s>: %s", sender, names[level], text);

    struct message *m = new_message();
#define NUMBER(key, format, v) snprintf(number, sizeof(number), format, v), set(m, key, number, 0)
    NUMBER("ASLMessageID", "%llu", (unsigned long long)++sent_count);
    NUMBER("Time", "%ld", (long)now.tv_sec);
    NUMBER("TimeNanoSec", "%d", now.tv_usec * 1000);
    NUMBER("Level", "%d", level);
    NUMBER("PID", "%d", getpid());
    NUMBER("UID", "%d", getuid());
    NUMBER("GID", "%d", getgid());
    set(m, "Host", host, 0);
    set(m, "Sender", sender, 0);
    set(m, "Facility", a ? a->facility : "user", 0);
    for (uint32_t k = 0; from && k < from->count; ++k)
        if (!find(m, g2h(from->attributes[k].key))) set(m, g2h(from->attributes[k].key), gp(from->attributes[k].value), 0);
    if (value_of(from, "Facility")) set(m, "Facility", value_of(from, "Facility"), 0);
    set(m, "Message", text, 0);
    pthread_mutex_lock(&lock);
    if (kept[KEPT - 1]) free_message(kept[KEPT - 1]);
    memmove(kept + 1, kept, sizeof(kept) - sizeof(kept[0]));
    kept[0] = m;
    pthread_mutex_unlock(&lock);
}

static void log_formatted(struct gcall *c, struct gva va)
{
    struct s32_buffer text;
    s32_buffer_init(&text);
    s32_format_log(&text, AS(c, 3), &va);
    post(object(A(c, 0), CLIENT_MAGIC), message_at(A(c, 1)), (int)A(c, 2), text.data);
    s32_buffer_free(&text);
    R32(c, 0);
}

BRIDGE(b_asl_log) { log_formatted(c, (struct gva){c->sp + 20}); }
BRIDGE(b_asl_vlog) { log_formatted(c, (struct gva){A(c, 4)}); }

BRIDGE(b_asl_send)
{
    struct message *m = message_at(A(c, 1));
    const char *text = value_of(m, "Message");
    post(object(A(c, 0), CLIENT_MAGIC), m, 7, text ? text : "");
    R32(c, 0);
}

static int same(const char *a, const char *b, size_t n, uint32_t op)
{
    return !(op & OP_CASEFOLD ? strncasecmp(a, b, n) : strncmp(a, b, n));
}

static int number(const char *text, long long *value)
{
    char *end;
    *value = strtoll(text, &end, 10);
    return end != text && !*end;
}

static int matches(const struct attribute *want, const struct message *m)
{
    const char *value = value_of(m, g2h(want->key)), *against = want->value ? g2h(want->value) : "";
    uint32_t op = want->op & OP_MASK;
    if (op == OP_MASK) return find(m, g2h(want->key)) != NULL;
    if (!value) return op == 6;
    size_t length = strlen(value), wanted = strlen(against);
    int order;
    if (want->op & OP_REGEX) {
        regex_t expression;
        if (regcomp(&expression, against, REG_EXTENDED | REG_NOSUB | (want->op & OP_CASEFOLD ? REG_ICASE : 0))) return 0;
        order = regexec(&expression, value, 0, NULL, 0) != 0;
        regfree(&expression);
    } else if (want->op & OP_NUMERIC) {
        long long a, b;
        if (!number(value, &a) || !number(against, &b)) return 0;
        order = a < b ? -1 : a > b;
    } else if (want->op & (OP_PREFIX | OP_SUFFIX)) {
        int found = 0;
        size_t first = want->op & OP_PREFIX ? 0 : length - wanted, last = want->op & OP_SUFFIX ? length - wanted : 0;
        for (size_t k = first; wanted <= length && k <= last && !found; ++k) found = same(value + k, against, wanted, want->op);
        order = !found;
    } else {
        order = want->op & OP_CASEFOLD ? strcasecmp(value, against) : strcmp(value, against);
    }
    return op & 1 && !order ? 1 : op & 2 && order > 0 ? 1 : op & 4 && order < 0;
}

BRIDGE(b_asl_search)
{
    struct message *query = message_at(A(c, 1));
    struct response *r = calloc(1, sizeof(*r));
    r->magic = RESPONSE_MAGIC;
    r->messages = calloc(KEPT, sizeof(*r->messages));
    pthread_mutex_lock(&lock);
    for (int k = KEPT - 1; k >= 0; --k) {
        int wanted = kept[k] != NULL;
        for (uint32_t n = 0; wanted && query && n < query->count; ++n) wanted = matches(&query->attributes[n], kept[k]);
        if (!wanted) continue;
        struct message *copy = new_message();
        for (uint32_t n = 0; n < kept[k]->count; ++n) set(copy, g2h(kept[k]->attributes[n].key), gp(kept[k]->attributes[n].value), 0);
        r->messages[r->count++] = handle_for_opaque(copy);
    }
    pthread_mutex_unlock(&lock);
    if (r->count) {
        R32(c, handle_for_opaque(r));
        return;
    }
    free(r->messages);
    free(r);
    R32(c, 0);
}

BRIDGE(b_aslresponse_next)
{
    struct response *r = list_at(A(c, 0));
    R32(c, r && r->next < r->count ? r->messages[r->next++] : 0);
}
BRIDGE(b_aslresponse_free) { release_list(A(c, 0)); }

/* the one set of functions for messages, lists and clients of Mac OS X 10.10 */
BRIDGE(b_asl_prev)
{
    struct response *r = list_at(A(c, 0));
    R32(c, r && r->next ? r->messages[--r->next] : 0);
}
BRIDGE(b_asl_reset_iteration)
{
    struct response *r = list_at(A(c, 0));
    if (r) r->next = A(c, 1) < r->count ? A(c, 1) : r->count;
}
BRIDGE(b_asl_count)
{
    struct response *r = list_at(A(c, 0));
    struct message *m = message_at(A(c, 0));
    R32(c, r ? r->count : m ? m->count : 0);
}
BRIDGE(b_asl_get_index)
{
    struct response *r = list_at(A(c, 0));
    R32(c, r && A(c, 1) < r->count ? r->messages[A(c, 1)] : 0);
}
BRIDGE(b_asl_get_type)
{
    struct message *m = message_at(A(c, 0));
    R32(c, m ? m->type : list_at(A(c, 0)) ? TYPE_LIST : object(A(c, 0), CLIENT_MAGIC) ? TYPE_CLIENT : UINT32_MAX);
}
static void put(struct gcall *c, int first)
{
    struct response *r = list_at(A(c, 0));
    struct message *m = message_at(A(c, 1));
    if (!r || !m) return;
    ++m->more_owners;
    r->messages = realloc(r->messages, (r->count + 1) * sizeof(*r->messages));
    if (first) memmove(r->messages + 1, r->messages, r->count * sizeof(*r->messages));
    r->messages[first ? 0 : r->count] = A(c, 1);
    ++r->count;
}
BRIDGE(b_asl_append) { put(c, 0); }
BRIDGE(b_asl_prepend) { put(c, 1); }
BRIDGE(b_asl_retain)
{
    struct message *m = message_at(A(c, 0));
    struct response *r = list_at(A(c, 0));
    struct client *a = object(A(c, 0), CLIENT_MAGIC);
    if (m) ++m->more_owners;
    if (r) ++r->more_owners;
    if (a) ++a->more_owners;
    R32(c, A(c, 0));
}
BRIDGE(b_asl_release)
{
    if (object(A(c, 0), CLIENT_MAGIC)) b_asl_close(c);
    release_message(A(c, 0));
    release_list(A(c, 0));
}
BRIDGE(b_asl_log_message)
{
    struct s32_buffer text;
    struct gva va = {c->sp + 12};
    s32_buffer_init(&text);
    s32_format_log(&text, AS(c, 1), &va);
    post(NULL, NULL, (int)A(c, 0), text.data);
    s32_buffer_free(&text);
    R32(c, 0);
}

static const struct bridge_def defs[] = {
#define D(name) BFN("_" #name, b_##name)
    D(asl_add_log_file), D(asl_close), D(asl_free), D(asl_get), D(asl_key), D(asl_log), D(asl_new), D(asl_open), D(asl_remove_log_file),
    D(asl_search), D(asl_send), D(asl_set), D(asl_set_filter), D(asl_set_query), D(asl_unset), D(asl_vlog), D(aslresponse_free), D(aslresponse_next),
    BFN("_asl_next", b_aslresponse_next), D(asl_prev), D(asl_reset_iteration), D(asl_count), D(asl_get_index), D(asl_get_type), D(asl_append),
    D(asl_prepend), D(asl_retain), D(asl_release), D(asl_log_message),
};

void bridge_system_log_register(void) { bridge_register(defs, sizeof(defs) / sizeof(defs[0])); }
