#include "bridge.h"
#include "format.h"
#include "handles.h"
#include "../cpu/cpu.h"
#include "../gmem.h"
#include "../log.h"
#include "longtail.h"

#pragma clang diagnostic ignored "-Wdeprecated-declarations"
#include <curl/curl.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

enum { WRITE, READ, HEADER, PROGRESS, DEBUG, IOCTL, SOCKOPT, OPENSOCKET, SEEK, XFERINFO, CLOSESOCKET, CALLBACKS };
enum { KIND_LONG, KIND_POINTER, KIND_FUNCTION, KIND_OFFSET };

struct easy {
    CURL *host;
    uint32_t handle, function[CALLBACKS], data[CALLBACKS], private_data, buffer, capacity;
    uint32_t text[64];
    struct curl_slist *lists[8];
    int kept_lists;
    struct curl_slist *nowhere;
};

struct multi {
    CURLM *host;
    uint32_t handle, message, socket_function, socket_data, timer_function, timer_data;
};

struct share {
    CURLSH *host;
    uint32_t handle, lock, unlock, data;
};

/* the option that gives the function, and the one that gives its first or last argument */
static const struct {
    int function, data;
} callback_options[CALLBACKS] = {
    [WRITE] = {CURLOPT_WRITEFUNCTION, CURLOPT_WRITEDATA},          [READ] = {CURLOPT_READFUNCTION, CURLOPT_READDATA},
    [HEADER] = {CURLOPT_HEADERFUNCTION, CURLOPT_HEADERDATA},       [PROGRESS] = {CURLOPT_PROGRESSFUNCTION, CURLOPT_PROGRESSDATA},
    [DEBUG] = {CURLOPT_DEBUGFUNCTION, CURLOPT_DEBUGDATA},          [IOCTL] = {CURLOPT_IOCTLFUNCTION, CURLOPT_IOCTLDATA},
    [SOCKOPT] = {CURLOPT_SOCKOPTFUNCTION, CURLOPT_SOCKOPTDATA},    [OPENSOCKET] = {CURLOPT_OPENSOCKETFUNCTION, CURLOPT_OPENSOCKETDATA},
    [SEEK] = {CURLOPT_SEEKFUNCTION, CURLOPT_SEEKDATA},             [XFERINFO] = {CURLOPT_XFERINFOFUNCTION, CURLOPT_XFERINFODATA},
    [CLOSESOCKET] = {CURLOPT_CLOSESOCKETFUNCTION, CURLOPT_CLOSESOCKETDATA},
};

static const int list_options[] = {CURLOPT_HTTPHEADER, CURLOPT_QUOTE, CURLOPT_POSTQUOTE, CURLOPT_TELNETOPTIONS,
                                   CURLOPT_PREQUOTE, CURLOPT_HTTP200ALIASES, CURLOPT_MAIL_RCPT, CURLOPT_RESOLVE};

static const uint32_t PAUSED_OR_FAILED = 0x10000000;

static uint32_t copy_in(struct easy *e, const void *data, size_t size)
{
    if (size > e->capacity) {
        gfree(e->buffer);
        e->capacity = (uint32_t)size + 4096;
        e->buffer = gmalloc(e->capacity);
    }
    if (data && size) memcpy(g2h(e->buffer), data, size);
    return e->buffer;
}

static size_t deliver(struct easy *e, uint32_t function, uint32_t data, const char *bytes, size_t size, size_t count)
{
    if (!function) {
        FILE *file = data ? bridge_host_file(data) : stdout;
        return file ? fwrite(bytes, size, count, file) : 0;
    }
    const uint32_t args[] = {copy_in(e, bytes, size * count), (uint32_t)size, (uint32_t)count, data};
    return (uint32_t)cpu_call(function, args, 4);
}

static size_t on_write(char *bytes, size_t size, size_t count, void *context)
{
    struct easy *e = context;
    return deliver(e, e->function[WRITE], e->data[WRITE], bytes, size, count);
}

static size_t on_header(char *bytes, size_t size, size_t count, void *context)
{
    struct easy *e = context;
    if (!e->function[HEADER] && !e->data[HEADER]) return size * count;
    return deliver(e, e->function[HEADER] ? e->function[HEADER] : e->function[WRITE], e->data[HEADER], bytes, size, count);
}

static size_t on_read(char *bytes, size_t size, size_t count, void *context)
{
    struct easy *e = context;
    if (!e->function[READ]) {
        FILE *file = e->data[READ] ? bridge_host_file(e->data[READ]) : stdin;
        return file ? fread(bytes, size, count, file) : 0;
    }
    const uint32_t buffer = copy_in(e, NULL, size * count), args[] = {buffer, (uint32_t)size, (uint32_t)count, e->data[READ]};
    uint32_t got = cpu_call(e->function[READ], args, 4);
    if (got < PAUSED_OR_FAILED && got <= size * count) memcpy(bytes, g2h(buffer), got);
    return got;
}

static int on_progress(void *context, double down_total, double down, double up_total, double up)
{
    struct easy *e = context;
    uint32_t args[9] = {e->data[PROGRESS]};
    const double values[] = {down_total, down, up_total, up};
    memcpy(args + 1, values, sizeof(values));
    return (int)cpu_call(e->function[PROGRESS], args, 9);
}

static int on_xferinfo(void *context, curl_off_t down_total, curl_off_t down, curl_off_t up_total, curl_off_t up)
{
    struct easy *e = context;
    uint32_t args[9] = {e->data[XFERINFO]};
    const curl_off_t values[] = {down_total, down, up_total, up};
    memcpy(args + 1, values, sizeof(values));
    return (int)cpu_call(e->function[XFERINFO], args, 9);
}

static int on_debug(CURL *host, curl_infotype type, char *bytes, size_t size, void *context)
{
    struct easy *e = context;
    uint32_t copy = gmalloc(size + 1);
    memcpy(g2h(copy), bytes, size);
    const uint32_t args[] = {e->handle, (uint32_t)type, copy, (uint32_t)size, e->data[DEBUG]};
    int result = (int)cpu_call(e->function[DEBUG], args, 5);
    gfree(copy);
    return result;
}

static curlioerr on_ioctl(CURL *host, int command, void *context)
{
    struct easy *e = context;
    const uint32_t args[] = {e->handle, (uint32_t)command, e->data[IOCTL]};
    return (curlioerr)cpu_call(e->function[IOCTL], args, 3);
}

static int on_seek(void *context, curl_off_t offset, int origin)
{
    struct easy *e = context;
    const uint32_t args[] = {e->data[SEEK], (uint32_t)offset, (uint32_t)((uint64_t)offset >> 32), (uint32_t)origin};
    return (int)cpu_call(e->function[SEEK], args, 4);
}

static int on_sockopt(void *context, curl_socket_t s, curlsocktype purpose)
{
    struct easy *e = context;
    const uint32_t args[] = {e->data[SOCKOPT], (uint32_t)s, (uint32_t)purpose};
    return (int)cpu_call(e->function[SOCKOPT], args, 3);
}

static curl_socket_t on_opensocket(void *context, curlsocktype purpose, struct curl_sockaddr *address)
{
    struct easy *e = context;
    size_t size = offsetof(struct curl_sockaddr, addr) + address->addrlen;
    uint32_t copy = gmalloc(size);
    memcpy(g2h(copy), address, size);
    const uint32_t args[] = {e->data[OPENSOCKET], (uint32_t)purpose, copy};
    int s = (int)cpu_call(e->function[OPENSOCKET], args, 3);
    memcpy(address, g2h(copy), size);
    gfree(copy);
    return s;
}

/* A connection that stays open in a multi or share handle calls this after its easy handle is gone. */
static int on_closesocket(void *context, curl_socket_t s)
{
    const uint32_t args[] = {(uint32_t)(uintptr_t)context, (uint32_t)s};
    return (int)cpu_call((uint32_t)((uintptr_t)context >> 32), args, 2);
}

static curl_socket_t open_loopback(void *context, curlsocktype purpose, struct curl_sockaddr *address)
{
    struct easy *e = context;
    if (!s32_sockaddr_is_loopback(&address->addr, address->addrlen)) return CURL_SOCKET_BAD;
    return e->function[OPENSOCKET] ? on_opensocket(context, purpose, address)
                                   : socket(address->family, address->socktype, address->protocol);
}

/* S32_NO_NETWORK also keeps host names from being looked up. */
static int refused(struct easy *e)
{
    char *text = NULL, *scheme = NULL, *host = NULL;
    if (!s32_network_disabled()) return 0;
    CURLU *url = curl_url();
    curl_easy_getinfo(e->host, CURLINFO_EFFECTIVE_URL, &text);
    curl_url_set(url, CURLUPART_URL, text, CURLU_GUESS_SCHEME | CURLU_NON_SUPPORT_SCHEME);
    curl_url_get(url, CURLUPART_SCHEME, &scheme, 0);
    curl_url_get(url, CURLUPART_HOST, &host, 0);
    int stop = !(scheme && !strcmp(scheme, "file")) && !(host && s32_host_is_loopback(host));
    if (stop) s32_debug("curl: the network is off (S32_NO_NETWORK)");
    curl_free(scheme);
    curl_free(host);
    curl_url_cleanup(url);
    return stop;
}

/* Such a transfer ends the way it does on a Mac without a connection: "Couldn't connect to server". */
static void cut_off(struct easy *e)
{
    char *text = NULL, *host = NULL, *port = NULL, *entry = NULL;
    CURLU *url = curl_url();
    curl_easy_getinfo(e->host, CURLINFO_EFFECTIVE_URL, &text);
    curl_url_set(url, CURLUPART_URL, text, CURLU_GUESS_SCHEME | CURLU_NON_SUPPORT_SCHEME);
    curl_url_get(url, CURLUPART_HOST, &host, 0);
    curl_url_get(url, CURLUPART_PORT, &port, CURLU_DEFAULT_PORT);
    if (host && port && asprintf(&entry, "%s:%s:192.0.2.1", host, port) > 0) { /* an address for documentation; open_loopback refuses it */
        curl_slist_free_all(e->nowhere);
        e->nowhere = curl_slist_append(NULL, entry);
        curl_easy_setopt(e->host, CURLOPT_RESOLVE, e->nowhere);
        curl_easy_setopt(e->host, CURLOPT_OPENSOCKETFUNCTION, open_loopback);
        curl_easy_setopt(e->host, CURLOPT_OPENSOCKETDATA, e);
        curl_easy_setopt(e->host, CURLOPT_PROXY, "");
    }
    free(entry);
    curl_free(host);
    curl_free(port);
    curl_url_cleanup(url);
}

static void set_callback_data(struct easy *e, int which)
{
    void *context = which == CLOSESOCKET ? (void *)((uintptr_t)e->function[which] << 32 | e->data[which]) : e;
    curl_easy_setopt(e->host, (CURLoption)callback_options[which].data, context);
}

static void set_callback(struct easy *e, int which)
{
    static void *const functions[CALLBACKS] = {
        [WRITE] = (void *)on_write, [READ] = (void *)on_read, [HEADER] = (void *)on_header, [PROGRESS] = (void *)on_progress,
        [DEBUG] = (void *)on_debug, [IOCTL] = (void *)on_ioctl, [SOCKOPT] = (void *)on_sockopt,
        [OPENSOCKET] = (void *)on_opensocket, [SEEK] = (void *)on_seek,
        [XFERINFO] = (void *)on_xferinfo, [CLOSESOCKET] = (void *)on_closesocket,
    };
    int always = which == WRITE || which == READ || which == HEADER;
    curl_easy_setopt(e->host, (CURLoption)callback_options[which].function, always || e->function[which] ? functions[which] : NULL);
    if (which == OPENSOCKET && s32_network_disabled()) curl_easy_setopt(e->host, CURLOPT_OPENSOCKETFUNCTION, open_loopback);
    set_callback_data(e, which);
}

static void set_up(struct easy *e)
{
    curl_easy_setopt(e->host, CURLOPT_PRIVATE, e);
    for (int k = 0; k < CALLBACKS; ++k) {
        if (k == WRITE || k == READ || k == HEADER || k == OPENSOCKET) set_callback(e, k);
        else set_callback_data(e, k);
    }
}

static struct easy *easy_of_host(CURL *host)
{
    void *found = NULL;
    if (host) curl_easy_getinfo(host, CURLINFO_PRIVATE, &found);
    return found;
}

static struct easy *easy_at(uint32_t handle) { return handle_is_opaque(handle) ? handle_host(handle) : NULL; }
static struct multi *multi_at(uint32_t handle) { return handle_is_opaque(handle) ? handle_host(handle) : NULL; }
static struct share *share_at(uint32_t handle) { return handle_is_opaque(handle) ? handle_host(handle) : NULL; }

static struct curl_slist *list_in(uint32_t list)
{
    struct curl_slist *copy = NULL;
    for (; list; list = gr32(list + 4)) copy = curl_slist_append(copy, gp(gr32(list)));
    return copy;
}

static uint32_t list_append(uint32_t list, uint32_t text)
{
    uint32_t node = gmalloc(8);
    if (!node) return 0;
    gw32(node, text);
    gw32(node + 4, 0);
    if (!list) return node;
    uint32_t last = list;
    while (gr32(last + 4)) last = gr32(last + 4);
    gw32(last + 4, node);
    return list;
}

static uint32_t list_out(const struct curl_slist *list)
{
    uint32_t copy = 0;
    for (; list; list = list->next) copy = list_append(copy, gstrdup(list->data ? list->data : ""));
    return copy;
}

static void free_lists(struct easy *e)
{
    for (size_t k = 0; k < sizeof(e->lists) / sizeof(e->lists[0]); ++k) {
        if (!e->kept_lists) curl_slist_free_all(e->lists[k]);
        e->lists[k] = NULL;
    }
}

static uint32_t adopt_easy(struct easy *e, CURL *host)
{
    e->host = host;
    e->handle = handle_for_opaque(e);
    set_up(e);
    return e->handle;
}

BRIDGE(b_easy_init)
{
    CURL *host = curl_easy_init();
    R32(c, host ? adopt_easy(calloc(1, sizeof(struct easy)), host) : 0);
}

BRIDGE(b_easy_duphandle)
{
    struct easy *from = easy_at(A(c, 0));
    CURL *host = from ? curl_easy_duphandle(from->host) : NULL;
    if (!host) {
        R32(c, 0);
        return;
    }
    struct easy *e = malloc(sizeof(*e));
    *e = *from;
    from->kept_lists = e->kept_lists = 1;
    e->buffer = e->capacity = 0;
    memset(e->text, 0, sizeof(e->text));
    R32(c, adopt_easy(e, host));
}

BRIDGE(b_easy_reset)
{
    struct easy *e = easy_at(A(c, 0));
    R32(c, 0);
    if (!e) return;
    curl_easy_reset(e->host);
    memset(e->function, 0, sizeof(e->function));
    memset(e->data, 0, sizeof(e->data));
    e->private_data = 0;
    free_lists(e);
    set_up(e);
}

BRIDGE(b_easy_cleanup)
{
    struct easy *e = easy_at(A(c, 0));
    R32(c, 0);
    if (!e) return;
    curl_easy_cleanup(e->host);
    free_lists(e);
    curl_slist_free_all(e->nowhere);
    for (size_t k = 0; k < sizeof(e->text) / sizeof(e->text[0]); ++k) gfree(e->text[k]);
    gfree(e->buffer);
    handle_drop(e->handle);
    free(e);
}

BRIDGE(b_easy_perform)
{
    struct easy *e = easy_at(A(c, 0));
    R32(c, !e ? CURLE_BAD_FUNCTION_ARGUMENT : refused(e) ? CURLE_COULDNT_CONNECT : (uint32_t)curl_easy_perform(e->host));
}

BRIDGE(b_easy_pause)
{
    struct easy *e = easy_at(A(c, 0));
    R32(c, e ? (uint32_t)curl_easy_pause(e->host, (int)A(c, 1)) : CURLE_BAD_FUNCTION_ARGUMENT);
}

static int set_known_pointer(struct easy *e, int option, uint32_t value, CURLcode *result)
{
    int known = 0;
    for (int k = 0; k < CALLBACKS; ++k) {
        if (option != callback_options[k].data) continue;
        e->data[k] = value;
        if (k == CLOSESOCKET) set_callback_data(e, k);
        known = 1;
    }
    if (known) return 1;
    for (size_t k = 0; k < sizeof(list_options) / sizeof(list_options[0]); ++k) {
        if (option != list_options[k]) continue;
        struct curl_slist *list = list_in(value);
        *result = curl_easy_setopt(e->host, (CURLoption)option, list);
        if (!e->kept_lists) curl_slist_free_all(e->lists[k]);
        e->lists[k] = list;
        return 1;
    }
    struct share *share = option == CURLOPT_SHARE ? share_at(value) : NULL;
    switch (option) {
    case CURLOPT_PRIVATE: e->private_data = value; return 1;
    case CURLOPT_SHARE: *result = curl_easy_setopt(e->host, CURLOPT_SHARE, share ? share->host : NULL); return 1;
    case CURLOPT_HTTPPOST: *result = curl_easy_setopt(e->host, CURLOPT_HTTPPOST, value ? handle_host(value) : NULL); return 1;
    case CURLOPT_STDERR: *result = curl_easy_setopt(e->host, CURLOPT_STDERR, value ? bridge_host_file(value) : stderr); return 1;
    case CURLOPT_SSL_CTX_DATA:
    case CURLOPT_SSH_KEYDATA: return 1;
    /* macOS no longer has the certificates that came with its curl; without a file it uses today's. */
    case CURLOPT_CAINFO: return value && !strncmp(gp(value), "/usr/share/curl/", 16) && access(gp(value), R_OK) != 0;
    default: return 0;
    }
}

BRIDGE(b_easy_setopt)
{
    struct easy *e = easy_at(A(c, 0));
    int option = (int)A(c, 1);
    uint32_t value = A(c, 2);
    CURLcode result = CURLE_OK;
    if (!e) {
        R32(c, CURLE_BAD_FUNCTION_ARGUMENT);
        return;
    }
    switch (option / 10000) {
    case KIND_LONG: result = curl_easy_setopt(e->host, (CURLoption)option, (long)(int32_t)value); break;
    case KIND_POINTER:
        if (!set_known_pointer(e, option, value, &result)) result = curl_easy_setopt(e->host, (CURLoption)option, gp(value));
        break;
    case KIND_FUNCTION:
        result = value ? CURLE_UNKNOWN_OPTION : CURLE_OK;
        for (int k = 0; k < CALLBACKS; ++k) {
            if (option != callback_options[k].function) continue;
            e->function[k] = value;
            set_callback(e, k);
            result = CURLE_OK;
        }
        break;
    case KIND_OFFSET: result = curl_easy_setopt(e->host, (CURLoption)option, (curl_off_t)AQ(c, 2)); break;
    default: result = CURLE_UNKNOWN_OPTION;
    }
    if (result) s32_debug("curl_easy_setopt(%d): error %d", option, result);
    R32(c, (uint32_t)result);
}

BRIDGE(b_easy_getinfo)
{
    struct easy *e = easy_at(A(c, 0));
    CURLINFO info = (CURLINFO)A(c, 1);
    uint32_t out = A(c, 2);
    union {
        char *text;
        long number;
        double real;
        curl_off_t offset;
        struct curl_slist *list;
    } v = {0};
    if (!e || !out) {
        R32(c, CURLE_BAD_FUNCTION_ARGUMENT);
        return;
    }
    if (info == CURLINFO_PRIVATE) {
        gw32(out, e->private_data);
        R32(c, CURLE_OK);
        return;
    }
    CURLcode result = curl_easy_getinfo(e->host, info, &v);
    R32(c, (uint32_t)result);
    if (result) return;
    switch ((uint32_t)info & CURLINFO_TYPEMASK) {
    case CURLINFO_STRING: {
        uint32_t *keep = &e->text[info & 63];
        gfree(*keep);
        *keep = v.text ? gstrdup(v.text) : 0;
        gw32(out, *keep);
        break;
    }
    case CURLINFO_LONG: gw32(out, (uint32_t)v.number); break;
    case CURLINFO_DOUBLE:
    case CURLINFO_OFF_T: memcpy(g2h(out), &v, 8); break;
    case CURLINFO_SLIST: {
        if (info == CURLINFO_CERTINFO) {
            static uint32_t none;
            if (!none) none = gcalloc(1, 8);
            gw32(out, none);
            break;
        }
        gw32(out, list_out(v.list));
        curl_slist_free_all(v.list);
        break;
    }
    }
}

BRIDGE(b_easy_send)
{
    struct easy *e = easy_at(A(c, 0));
    size_t sent = 0;
    R32(c, e ? (uint32_t)curl_easy_send(e->host, AP(c, 1), A(c, 2), &sent) : CURLE_BAD_FUNCTION_ARGUMENT);
    if (A(c, 3)) gw32(A(c, 3), (uint32_t)sent);
}

BRIDGE(b_easy_recv)
{
    struct easy *e = easy_at(A(c, 0));
    size_t got = 0;
    R32(c, e ? (uint32_t)curl_easy_recv(e->host, AP(c, 1), A(c, 2), &got) : CURLE_BAD_FUNCTION_ARGUMENT);
    if (A(c, 3)) gw32(A(c, 3), (uint32_t)got);
}

static uint32_t taken(char *text, size_t length)
{
    uint32_t copy = text ? gmemdup(text, length + 1) : 0;
    curl_free(text);
    return copy;
}

BRIDGE(b_easy_escape)
{
    char *text = curl_escape(AS(c, 1), (int)A(c, 2));
    R32(c, taken(text, text ? strlen(text) : 0));
}

BRIDGE(b_easy_unescape)
{
    int length = 0;
    char *text = curl_easy_unescape(NULL, AS(c, 1), (int)A(c, 2), &length);
    if (A(c, 3)) gw32(A(c, 3), (uint32_t)length);
    R32(c, taken(text, (size_t)length));
}

BRIDGE(b_escape)
{
    char *text = curl_escape(AS(c, 0), (int)A(c, 1));
    R32(c, taken(text, text ? strlen(text) : 0));
}

BRIDGE(b_unescape)
{
    char *text = curl_unescape(AS(c, 0), (int)A(c, 1));
    R32(c, taken(text, text ? strlen(text) : 0));
}

BRIDGE(b_getenv)
{
    char *text = curl_getenv(AS(c, 0));
    R32(c, taken(text, text ? strlen(text) : 0));
}

BRIDGE(b_free) { gfree(A(c, 0)); R32(c, 0); }
BRIDGE(b_easy_strerror) { R32(c, s32_static_string(curl_easy_strerror((CURLcode)A(c, 0)))); }
BRIDGE(b_multi_strerror) { R32(c, s32_static_string(curl_multi_strerror((CURLMcode)A(c, 0)))); }
BRIDGE(b_share_strerror) { R32(c, s32_static_string(curl_share_strerror((CURLSHcode)A(c, 0)))); }
BRIDGE(b_version) { R32(c, s32_static_string(curl_version())); }
BRIDGE(b_getdate) { R32(c, (uint32_t)curl_getdate(AS(c, 0), NULL)); }
BRIDGE(b_strequal) { R32(c, !strcasecmp(AS(c, 0), AS(c, 1))); }
BRIDGE(b_strnequal) { R32(c, !strncasecmp(AS(c, 0), AS(c, 1), A(c, 2))); }
BRIDGE(b_global_init) { R32(c, (uint32_t)curl_global_init((long)(int32_t)A(c, 0))); }
BRIDGE(b_global_cleanup) { curl_global_cleanup(); R32(c, 0); }

BRIDGE(b_version_info)
{
    static uint32_t made;
    if (!made) {
        const curl_version_info_data *v = curl_version_info(CURLVERSION_FOURTH);
        uint32_t count = 0;
        while (v->protocols && v->protocols[count]) ++count;
        uint32_t names = gcalloc(count + 1, 4), info = gcalloc(14, 4);
        for (uint32_t k = 0; k < count; ++k) gw32(names + 4 * k, s32_static_string(v->protocols[k]));
        const uint32_t words[14] = {
            CURLVERSION_FOURTH, s32_static_string(v->version), v->version_num, s32_static_string(v->host), (uint32_t)v->features,
            v->ssl_version ? s32_static_string(v->ssl_version) : 0, 0, v->libz_version ? s32_static_string(v->libz_version) : 0, names,
            v->ares ? s32_static_string(v->ares) : 0, (uint32_t)v->ares_num, v->libidn ? s32_static_string(v->libidn) : 0,
            (uint32_t)v->iconv_ver_num, v->libssh_version ? s32_static_string(v->libssh_version) : 0};
        memcpy(g2h(info), words, sizeof(words));
        made = info;
    }
    R32(c, made);
}

BRIDGE(b_slist_append)
{
    uint32_t text = gstrdup(AS(c, 1));
    R32(c, text ? list_append(A(c, 0), text) : 0);
}

BRIDGE(b_slist_free_all)
{
    for (uint32_t list = A(c, 0), next; list; list = next) {
        next = gr32(list + 4);
        gfree(gr32(list));
        gfree(list);
    }
    R32(c, 0);
}

enum { MAX_FIELDS = 32 };

static int add_field(struct curl_forms *fields, int *count, CURLformoption option, uint32_t value, struct curl_slist **list)
{
    if (*count >= MAX_FIELDS) return CURL_FORMADD_MEMORY;
    const char *converted = gp(value);
    switch (option) {
    case CURLFORM_NAMELENGTH:
    case CURLFORM_CONTENTSLENGTH:
    case CURLFORM_BUFFERLENGTH: converted = (const char *)(uintptr_t)value; break;
    case CURLFORM_CONTENTHEADER: converted = (const char *)(*list = list_in(value)); break;
    case CURLFORM_STREAM: return CURL_FORMADD_UNKNOWN_OPTION;
    default: break;
    }
    fields[(*count)++] = (struct curl_forms){option, converted};
    return 0;
}

BRIDGE(b_formadd)
{
    struct curl_forms fields[MAX_FIELDS + 1];
    struct curl_slist *list = NULL;
    int count = 0, error = 0;
    unsigned at = 2;
    for (CURLformoption option; !error && (option = (CURLformoption)A(c, at++)) != CURLFORM_END;) {
        if (option != CURLFORM_ARRAY) {
            error = add_field(fields, &count, option, A(c, at++), &list);
            continue;
        }
        for (uint32_t p = A(c, at++); p && !error && gr32(p) != CURLFORM_END; p += 8)
            error = add_field(fields, &count, (CURLformoption)gr32(p), gr32(p + 4), &list);
    }
    fields[count] = (struct curl_forms){CURLFORM_END, NULL};
    if (!error) {
        struct curl_httppost *first = gr32(A(c, 0)) ? handle_host(gr32(A(c, 0))) : NULL;
        struct curl_httppost *last = first;
        while (last && last->next) last = last->next;
        error = (int)curl_formadd(&first, &last, CURLFORM_ARRAY, fields, CURLFORM_END);
        gw32(A(c, 0), first ? handle_for_opaque(first) : 0);
        gw32(A(c, 1), last ? handle_for_opaque(last) : 0);
    }
    R32(c, (uint32_t)error);
}

BRIDGE(b_formfree)
{
    struct curl_httppost *form = A(c, 0) ? handle_host(A(c, 0)) : NULL;
    for (struct curl_httppost *p = form; p; p = p->next)
        if (handle_existing(p)) handle_drop(handle_existing(p));
    curl_formfree(form);
    R32(c, 0);
}

struct form_reader {
    uint32_t function, argument;
};

static size_t on_form(void *context, const char *bytes, size_t size)
{
    struct form_reader *r = context;
    uint32_t copy = gmalloc(size + 1);
    memcpy(g2h(copy), bytes, size);
    const uint32_t args[] = {r->argument, copy, (uint32_t)size};
    uint32_t took = cpu_call(r->function, args, 3);
    gfree(copy);
    return took;
}

BRIDGE(b_formget)
{
    struct form_reader r = {A(c, 2), A(c, 1)};
    R32(c, (uint32_t)curl_formget(A(c, 0) ? handle_host(A(c, 0)) : NULL, &r, on_form));
}

BRIDGE(b_multi_init)
{
    struct multi *m = calloc(1, sizeof(*m));
    m->host = curl_multi_init();
    R32(c, m->handle = handle_for_opaque(m));
}

#define MULTI(c)                                 \
    struct multi *m = multi_at(A(c, 0));         \
    if (!m) {                                    \
        R32(c, (uint32_t)CURLM_BAD_HANDLE);      \
        return;                                  \
    }

BRIDGE(b_multi_cleanup)
{
    MULTI(c);
    R32(c, (uint32_t)curl_multi_cleanup(m->host));
    gfree(m->message);
    handle_drop(m->handle);
    free(m);
}

BRIDGE(b_multi_add_handle)
{
    MULTI(c);
    struct easy *e = easy_at(A(c, 1));
    if (e && refused(e)) cut_off(e);
    R32(c, (uint32_t)(e ? curl_multi_add_handle(m->host, e->host) : CURLM_BAD_EASY_HANDLE));
}

BRIDGE(b_multi_remove_handle)
{
    MULTI(c);
    struct easy *e = easy_at(A(c, 1));
    R32(c, (uint32_t)(e ? curl_multi_remove_handle(m->host, e->host) : CURLM_BAD_EASY_HANDLE));
}

BRIDGE(b_multi_perform) { MULTI(c); R32(c, (uint32_t)curl_multi_perform(m->host, AP(c, 1))); }
BRIDGE(b_multi_fdset) { MULTI(c); R32(c, (uint32_t)curl_multi_fdset(m->host, AP(c, 1), AP(c, 2), AP(c, 3), AP(c, 4))); }
BRIDGE(b_multi_socket) { MULTI(c); R32(c, (uint32_t)curl_multi_socket(m->host, (int)A(c, 1), AP(c, 2))); }
BRIDGE(b_multi_socket_all) { MULTI(c); R32(c, (uint32_t)curl_multi_socket_all(m->host, AP(c, 1))); }
BRIDGE(b_multi_socket_action) { MULTI(c); R32(c, (uint32_t)curl_multi_socket_action(m->host, (int)A(c, 1), (int)A(c, 2), AP(c, 3))); }
BRIDGE(b_multi_assign) { MULTI(c); R32(c, (uint32_t)curl_multi_assign(m->host, (int)A(c, 1), (void *)(uintptr_t)A(c, 2))); }

BRIDGE(b_multi_wait) { MULTI(c); R32(c, (uint32_t)curl_multi_wait(m->host, AP(c, 1), A(c, 2), (int)A(c, 3), AP(c, 4))); }

BRIDGE(b_multi_timeout)
{
    MULTI(c);
    long wait = -1;
    R32(c, (uint32_t)curl_multi_timeout(m->host, &wait));
    if (A(c, 1)) gw32(A(c, 1), (uint32_t)wait);
}

BRIDGE(b_multi_info_read)
{
    struct multi *m = multi_at(A(c, 0));
    int left = 0;
    const CURLMsg *message = m ? curl_multi_info_read(m->host, &left) : NULL;
    if (A(c, 1)) gw32(A(c, 1), (uint32_t)left);
    R32(c, 0);
    if (!message) return;
    struct easy *e = easy_of_host(message->easy_handle);
    if (!m->message) m->message = gmalloc(12);
    gw32(m->message, (uint32_t)message->msg);
    gw32(m->message + 4, e ? e->handle : 0);
    gw32(m->message + 8, (uint32_t)message->data.result);
    R32(c, m->message);
}

static int on_socket(CURL *host, curl_socket_t s, int what, void *context, void *assigned)
{
    struct multi *m = context;
    struct easy *e = easy_of_host(host);
    const uint32_t args[] = {e ? e->handle : 0, (uint32_t)s, (uint32_t)what, m->socket_data, (uint32_t)(uintptr_t)assigned};
    return (int)cpu_call(m->socket_function, args, 5);
}

static int on_timer(CURLM *host, long wait, void *context)
{
    struct multi *m = context;
    const uint32_t args[] = {m->handle, (uint32_t)wait, m->timer_data};
    return (int)cpu_call(m->timer_function, args, 3);
}

BRIDGE(b_multi_setopt)
{
    MULTI(c);
    int option = (int)A(c, 1);
    uint32_t value = A(c, 2);
    CURLMcode result = CURLM_OK;
    switch (option) {
    case CURLMOPT_SOCKETDATA: m->socket_data = value; break;
    case CURLMOPT_TIMERDATA: m->timer_data = value; break;
    case CURLMOPT_SOCKETFUNCTION:
        m->socket_function = value;
        curl_multi_setopt(m->host, CURLMOPT_SOCKETDATA, m);
        result = curl_multi_setopt(m->host, CURLMOPT_SOCKETFUNCTION, value ? on_socket : NULL);
        break;
    case CURLMOPT_TIMERFUNCTION:
        m->timer_function = value;
        curl_multi_setopt(m->host, CURLMOPT_TIMERDATA, m);
        result = curl_multi_setopt(m->host, CURLMOPT_TIMERFUNCTION, value ? on_timer : NULL);
        break;
    default:
        result = option / 10000 == KIND_LONG ? curl_multi_setopt(m->host, (CURLMoption)option, (long)(int32_t)value)
                 : option / 10000 == KIND_OFFSET ? curl_multi_setopt(m->host, (CURLMoption)option, (curl_off_t)AQ(c, 2))
                                                 : CURLM_UNKNOWN_OPTION;
    }
    R32(c, (uint32_t)result);
}

BRIDGE(b_share_init)
{
    struct share *s = calloc(1, sizeof(*s));
    s->host = curl_share_init();
    R32(c, s->handle = handle_for_opaque(s));
}

BRIDGE(b_share_cleanup)
{
    struct share *s = share_at(A(c, 0));
    CURLSHcode result = s ? curl_share_cleanup(s->host) : CURLSHE_INVALID;
    if (result == CURLSHE_OK) {
        handle_drop(s->handle);
        free(s);
    }
    R32(c, (uint32_t)result);
}

static void on_lock(CURL *host, curl_lock_data data, curl_lock_access access, void *context)
{
    struct share *s = context;
    struct easy *e = easy_of_host(host);
    const uint32_t args[] = {e ? e->handle : 0, (uint32_t)data, (uint32_t)access, s->data};
    if (s->lock) cpu_call(s->lock, args, 4);
}

static void on_unlock(CURL *host, curl_lock_data data, void *context)
{
    struct share *s = context;
    struct easy *e = easy_of_host(host);
    const uint32_t args[] = {e ? e->handle : 0, (uint32_t)data, s->data};
    if (s->unlock) cpu_call(s->unlock, args, 3);
}

BRIDGE(b_share_setopt)
{
    struct share *s = share_at(A(c, 0));
    uint32_t value = A(c, 2);
    CURLSHcode result = s ? curl_share_setopt(s->host, CURLSHOPT_USERDATA, s) : CURLSHE_INVALID;
    if (result) {
        R32(c, (uint32_t)result);
        return;
    }
    switch (A(c, 1)) {
    case CURLSHOPT_LOCKFUNC:
        s->lock = value;
        result = curl_share_setopt(s->host, CURLSHOPT_LOCKFUNC, value ? on_lock : NULL);
        break;
    case CURLSHOPT_UNLOCKFUNC:
        s->unlock = value;
        result = curl_share_setopt(s->host, CURLSHOPT_UNLOCKFUNC, value ? on_unlock : NULL);
        break;
    case CURLSHOPT_USERDATA: s->data = value; break;
    case CURLSHOPT_SHARE:
    case CURLSHOPT_UNSHARE: result = curl_share_setopt(s->host, (CURLSHoption)A(c, 1), (int)value); break;
    default: result = CURLSHE_BAD_OPTION;
    }
    R32(c, (uint32_t)result);
}

static uint32_t formatted(const char *format, uint32_t list, struct s32_buffer *text)
{
    struct gva va = {list};
    s32_buffer_init(text);
    s32_format(text, format, &va);
    return (uint32_t)text->length;
}

static void print_to(struct gcall *c, FILE *file, const char *format, uint32_t list)
{
    struct s32_buffer text;
    R32(c, formatted(format, list, &text));
    if (file) fwrite(text.data, 1, text.length, file);
    s32_buffer_free(&text);
}

static void print_into(struct gcall *c, uint32_t out, uint32_t room, const char *format, uint32_t list)
{
    struct s32_buffer text;
    uint32_t length = formatted(format, list, &text), fits = room && length >= room ? room - 1 : length;
    if (room) {
        memcpy(g2h(out), text.data, fits);
        gw8(out + fits, 0);
    }
    R32(c, room ? fits : 0);
    s32_buffer_free(&text);
}

static void print_new(struct gcall *c, const char *format, uint32_t list)
{
    struct s32_buffer text;
    uint32_t length = formatted(format, list, &text), copy = gmalloc(length + 1);
    memcpy(g2h(copy), text.data, length);
    gw8(copy + length, 0);
    R32(c, copy);
    s32_buffer_free(&text);
}

static uint32_t after(const struct gcall *c, unsigned count) { return c->sp + 4 + 4 * count; }

BRIDGE(b_mprintf) { print_to(c, stdout, AS(c, 0), after(c, 1)); }
BRIDGE(b_mvprintf) { print_to(c, stdout, AS(c, 0), A(c, 1)); }
BRIDGE(b_mfprintf) { print_to(c, bridge_host_file(A(c, 0)), AS(c, 1), after(c, 2)); }
BRIDGE(b_mvfprintf) { print_to(c, bridge_host_file(A(c, 0)), AS(c, 1), A(c, 2)); }
BRIDGE(b_msprintf) { print_into(c, A(c, 0), UINT32_MAX, AS(c, 1), after(c, 2)); }
BRIDGE(b_mvsprintf) { print_into(c, A(c, 0), UINT32_MAX, AS(c, 1), A(c, 2)); }
BRIDGE(b_msnprintf) { print_into(c, A(c, 0), A(c, 1), AS(c, 2), after(c, 3)); }
BRIDGE(b_mvsnprintf) { print_into(c, A(c, 0), A(c, 1), AS(c, 2), A(c, 3)); }
BRIDGE(b_maprintf) { print_new(c, AS(c, 0), after(c, 1)); }
BRIDGE(b_mvaprintf) { print_new(c, AS(c, 0), A(c, 1)); }

static const struct bridge_def defs[] = {
    BFN("_curl_easy_init", b_easy_init),
    BFN("_curl_easy_duphandle", b_easy_duphandle),
    BFN("_curl_easy_reset", b_easy_reset),
    BFN("_curl_easy_cleanup", b_easy_cleanup),
    BFN("_curl_easy_perform", b_easy_perform),
    BFN("_curl_easy_pause", b_easy_pause),
    BFN("_curl_easy_setopt", b_easy_setopt),
    BFN("_curl_easy_getinfo", b_easy_getinfo),
    BFN("_curl_easy_send", b_easy_send),
    BFN("_curl_easy_recv", b_easy_recv),
    BFN("_curl_easy_escape", b_easy_escape),
    BFN("_curl_easy_unescape", b_easy_unescape),
    BFN("_curl_easy_strerror", b_easy_strerror),
    BFN("_curl_escape", b_escape),
    BFN("_curl_unescape", b_unescape),
    BFN("_curl_getenv", b_getenv),
    BFN("_curl_free", b_free),
    BFN("_curl_version", b_version),
    BFN("_curl_version_info", b_version_info),
    BFN("_curl_getdate", b_getdate),
    BFN("_curl_strequal", b_strequal),
    BFN("_curl_strnequal", b_strnequal),
    BFN("_curl_global_init", b_global_init),
    BFN("_curl_global_init_mem", b_global_init),
    BFN("_curl_global_cleanup", b_global_cleanup),
    BFN("_curl_slist_append", b_slist_append),
    BFN("_curl_slist_free_all", b_slist_free_all),
    BFN("_curl_formadd", b_formadd),
    BFN("_curl_formfree", b_formfree),
    BFN("_curl_formget", b_formget),
    BFN("_curl_multi_init", b_multi_init),
    BFN("_curl_multi_cleanup", b_multi_cleanup),
    BFN("_curl_multi_add_handle", b_multi_add_handle),
    BFN("_curl_multi_remove_handle", b_multi_remove_handle),
    BFN("_curl_multi_perform", b_multi_perform),
    BFN("_curl_multi_fdset", b_multi_fdset),
    BFN("_curl_multi_socket", b_multi_socket),
    BFN("_curl_multi_socket_all", b_multi_socket_all),
    BFN("_curl_multi_socket_action", b_multi_socket_action),
    BFN("_curl_multi_assign", b_multi_assign),
    BFN("_curl_multi_timeout", b_multi_timeout),
    BFN("_curl_multi_wait", b_multi_wait),
    BFN("_curl_multi_info_read", b_multi_info_read),
    BFN("_curl_multi_setopt", b_multi_setopt),
    BFN("_curl_multi_strerror", b_multi_strerror),
    BFN("_curl_share_init", b_share_init),
    BFN("_curl_share_cleanup", b_share_cleanup),
    BFN("_curl_share_setopt", b_share_setopt),
    BFN("_curl_share_strerror", b_share_strerror),
    BFN("_curl_mprintf", b_mprintf),
    BFN("_curl_mvprintf", b_mvprintf),
    BFN("_curl_mfprintf", b_mfprintf),
    BFN("_curl_mvfprintf", b_mvfprintf),
    BFN("_curl_msprintf", b_msprintf),
    BFN("_curl_mvsprintf", b_mvsprintf),
    BFN("_curl_msnprintf", b_msnprintf),
    BFN("_curl_mvsnprintf", b_mvsnprintf),
    BFN("_curl_maprintf", b_maprintf),
    BFN("_curl_mvaprintf", b_mvaprintf),
};

void bridge_curl_register(void) { bridge_register(defs, sizeof(defs) / sizeof(defs[0])); }
