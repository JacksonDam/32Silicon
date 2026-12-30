#import "carbon_ui.h"

#include "ae_desc.h"
#include "carbon_files.h"
#include "cf.h"
#include "panels.h"
#include "../log.h"

#include <dirent.h>
#include <limits.h>
#include <sys/stat.h>
#include <unistd.h>

#pragma clang diagnostic ignored "-Wdeprecated-declarations"

void carbon_add_dispatch_hook(void (*hook)(void));
int carbon_windows_needing_update(uint32_t *out, int max);

enum { K_GETFILE, K_CHOOSEFILE, K_CHOOSEFOLDER, K_CHOOSEVOLUME, K_CHOOSEOBJECT, K_PUTFILE, K_NEWFOLDER, K_ASKSAVE,
       K_ASKDISCARD, K_ASKREVIEW };
enum { S_CREATED, S_RUNNING, S_ENDED };
enum {
    M_EVENT = 0,
    M_CUSTOMIZE = 1,
    M_START = 2,
    M_TERMINATE = 3,
    M_NEWLOCATION = 5,
    M_SHOWDESKTOP = 6,
    M_SELECTENTRY = 7,
    M_POPUP = 8,
    M_ACCEPT = 9,
    M_CANCEL = 10,
    M_USERACTION = 12,
    M_OPENSELECTION = (int)0x80000000,
};
enum { A_NONE, A_CANCEL, A_OPEN, A_SAVEAS, A_CHOOSE, A_NEWFOLDER, A_SAVECHANGES, A_DONTSAVE, A_DISCARD, A_REVIEW,
       A_DISCARDDOCS };
enum {
    F_NOTYPEPOPUP = 0x1,
    F_MULTIPLE = 0x80,
    F_INVISIBLE = 0x100,
    F_DONTRESOLVE = 0x200,
    F_SELECTDEFAULT = 0x400,
    F_ALLREADABLE = 0x800,
    F_OPENPACKAGES = 0x2000,
    F_DONTCONFIRM = 0x10000,
    F_PRESERVEEXT = 0x20000,
    F_DEFAULTS = 0xE4,
};
enum { ST_DONTOPEN = 1, ST_DONTSAVE = 2, ST_DONTCHOOSE = 4, ST_DONTNEWFOLDER = 0x10 };
enum { E_WRONG_STATE = -5694, E_WRONG_CLASS = -5695, E_FAILED = -5697, E_UNKNOWN = -5698, E_COERCION = -1700 };
enum { MOD_SYSTEM = 1, MOD_APP = 2, MOD_WINDOW = 3, MOD_NONE = 0 };
enum { O_SIZE = 66, R_SIZE = 256, CB_SIZE = 254, SPEC_SIZE = 512, INFO_SIZE = 268 };

struct nav;

@interface S32NavDialog : NSObject {
@public
    struct nav *nav;
}
@end

struct nav {
    S32NavDialog *obj;
    uint32_t ref;
    int kind, state, classic;
    uint32_t flags, modality, parent, pref_key;
    int16_t location_v, location_h;
    CFStringRef client_name, title, action_label, cancel_label, message;
    CFMutableStringRef save_name;
    CFArrayRef popup_ext, utis;
    int has_utis;
    uint32_t event_proc, filter_proc, preview_proc, client_data;
    OSType *types;
    int ntypes;
    OSType file_type, file_creator;
    uint32_t ask_action, doc_count;
    char location[PATH_MAX];
    char **sel;
    int nsel;
    int ext_hidden;
    uint32_t action_state;
    uint8_t popup[SPEC_SIZE];
    int16_t custom[4];
    int16_t edit_sel[2];
    uint32_t sort_key, sort_order;
    int action, has_action;
    int queued, waiting, has_pending;
    struct panel_answer pending;
    struct panel_waiter waiter;
    uint32_t *controls;
    int ncontrols;
    id panel;
    struct nav *next, *queue_next;
};

static struct nav *dialogs, *queue_first;

static struct nav *nav_of(uint32_t ref)
{
    if (!ref) return NULL;
    id obj = (id)s32_cf_from_guest(ref);
    for (struct nav *d = dialogs; d; d = d->next) {
        if (d->obj == obj && d->ref == ref) return d;
    }
    return NULL;
}

static int is_file_kind(int kind) { return kind <= K_NEWFOLDER; }
static int takes_several(const struct nav *d)
{
    return (d->kind == K_GETFILE || d->kind == K_CHOOSEOBJECT) && (d->flags & F_MULTIPLE);
}

static const char *kind_name(int kind)
{
    static const char *names[] = {"a Navigation Services get file dialog", "a choose file dialog",
                                  "a choose folder dialog", "a choose volume dialog", "a choose object dialog",
                                  "a put file dialog", "a new folder dialog", "an ask save changes dialog",
                                  "an ask discard changes dialog", "an ask review documents dialog"};
    return names[kind];
}

static void free_selection(struct nav *d)
{
    for (int k = 0; k < d->nsel; ++k) free(d->sel[k]);
    free(d->sel);
    d->sel = NULL;
    d->nsel = 0;
}

static void set_selection(struct nav *d, char **paths, int n)
{
    free_selection(d);
    d->sel = calloc((size_t)(n ? n : 1), sizeof(char *));
    for (int k = 0; k < n; ++k) d->sel[k] = strdup(paths[k]);
    d->nsel = n;
}

static int same_selection(const struct nav *d, char **paths, int n)
{
    if (n != d->nsel) return 0;
    for (int k = 0; k < n; ++k) {
        if (strcmp(paths[k], d->sel[k])) return 0;
    }
    return 1;
}

static void release_cf(CFTypeRef *p)
{
    if (*p) CFRelease(*p);
    *p = NULL;
}

@implementation S32NavDialog
- (void)dealloc
{
    struct nav *d = nav;
    if (d) {
        for (struct nav **p = &dialogs; *p; p = &(*p)->next) {
            if (*p == d) {
                *p = d->next;
                break;
            }
        }
        release_cf((CFTypeRef *)&d->client_name);
        release_cf((CFTypeRef *)&d->title);
        release_cf((CFTypeRef *)&d->action_label);
        release_cf((CFTypeRef *)&d->cancel_label);
        release_cf((CFTypeRef *)&d->message);
        release_cf((CFTypeRef *)&d->save_name);
        release_cf((CFTypeRef *)&d->popup_ext);
        release_cf((CFTypeRef *)&d->utis);
        if (d->waiting) panel_waiter_remove(&d->waiter);
        if (d->has_pending) panel_free(&d->pending);
        free_selection(d);
        free(d->types);
        free(d->controls);
        [d->panel release];
        free(d);
        nav = NULL;
    }
    [super dealloc];
}

- (id)forwardingTargetForSelector:(SEL)sel
{
    return nav && nav->panel && [nav->panel respondsToSelector:sel] ? nav->panel : nil;
}

- (NSMethodSignature *)methodSignatureForSelector:(SEL)sel
{
    NSMethodSignature *s = [super methodSignatureForSelector:sel];
    return s ? s : [NSMethodSignature signatureWithObjCTypes:"@@:"];
}

- (void)forwardInvocation:(NSInvocation *)invocation
{
    s32_warn("navigation services: %s sent to a dialog without a panel; answering 0", sel_getName([invocation selector]));
    NSUInteger n = [[invocation methodSignature] methodReturnLength];
    if (n) {
        void *zero = calloc(1, n);
        [invocation setReturnValue:zero];
        free(zero);
    }
}
@end

static void default_location(char *out, size_t size)
{
    const char *home = getenv("HOME");
    char docs[PATH_MAX];
    struct stat st;
    snprintf(docs, sizeof(docs), "%s/Documents", home ? home : "");
    if (stat(docs, &st) == 0 && S_ISDIR(st.st_mode)) s32_canonical(docs, out, size);
    else s32_canonical(home && *home ? home : "/", out, size);
}

static void desktop_location(char *out, size_t size)
{
    const char *home = getenv("HOME");
    char path[PATH_MAX];
    snprintf(path, sizeof(path), "%s/Desktop", home ? home : "");
    s32_canonical(path, out, size);
}

static int is_dir(const char *path)
{
    struct stat st;
    return stat(path, &st) == 0 && S_ISDIR(st.st_mode);
}

static int is_package(const char *path)
{
    @autoreleasepool {
        return [[NSWorkspace sharedWorkspace] isFilePackageAtPath:[NSString stringWithUTF8String:path]];
    }
}


static struct ae_record *fsref_record(const char *path)
{
    if (access(path, F_OK) != 0) return NULL;
    uint32_t temp = gcalloc(1, 80);
    s32_fsref_store(temp, path);
    struct ae_record *r = ae_new_data('fsrf', g2h(temp), 80);
    gfree(temp);
    return r;
}

static struct ae_record *fss_record(const char *path)
{
    uint32_t temp = gcalloc(1, 70);
    if (is_dir(path)) {
        char canonical[PATH_MAX];
        s32_canonical(path, canonical, sizeof(canonical));
        gw16(temp, (uint16_t)S32_VOLUME_REFNUM);
        gw32(temp + 2, strcmp(canonical, "/") ? s32_node_id(canonical) : S32_ROOT_ID);
    } else {
        s32_spec_store(temp, path);
    }
    struct ae_record *r = ae_new_data('fss ', g2h(temp), 70);
    gfree(temp);
    return r;
}

static struct ae_record *path_list(char **paths, int n, int fss)
{
    struct ae_record *list = ae_new_list(0);
    for (int k = 0; k < n; ++k) {
        struct ae_record *item = fss ? fss_record(paths[k]) : fsref_record(paths[k]);
        if (item) ae_put_nth(list, 0, item);
    }
    return list;
}

static uint32_t new_desc(struct ae_record *r)
{
    uint32_t desc = gcalloc(1, 8);
    ae_store(desc, r);
    return desc;
}

static void dispose_desc(uint32_t desc)
{
    struct ae_record *r = s32_ae_record_for_handle(gr32(desc + 4));
    if (r) ae_free_value(r);
    ae_store_null(desc);
}

static void free_desc(uint32_t desc)
{
    dispose_desc(desc);
    gfree(desc);
}

static int record_path(const struct ae_record *r, char *out, size_t size)
{
    struct ae_record *ref = NULL;
    if (!r || ae_coerce(r, 'fsrf', &ref) != noErr || !ref || ref->size < 80) {
        ae_free_value(ref);
        return 0;
    }
    uint32_t temp = gmalloc(80);
    memcpy(g2h(temp), ref->data, 80);
    const char *p = s32_fsref_path(temp);
    int ok = p && strlcpy(out, p, size) < size;
    gfree(temp);
    ae_free_value(ref);
    return ok;
}

static int desc_path(uint32_t desc, char *out, size_t size) { return desc && record_path(s32_ae_desc_record(desc), out, size); }

static char **desc_paths(uint32_t desc, int *n)
{
    *n = 0;
    struct ae_record *r = desc ? s32_ae_desc_record(desc) : NULL;
    if (!r) return NULL;
    char **out = calloc(r->kind == AE_DATA ? 1 : r->count + 1, sizeof(char *));
    char path[PATH_MAX];
    if (r->kind == AE_DATA) {
        if (record_path(r, path, sizeof(path))) out[(*n)++] = strdup(path);
        return out;
    }
    for (uint32_t k = 1; k <= r->count; ++k) {
        if (record_path(ae_nth(r, (int32_t)k, NULL), path, sizeof(path))) out[(*n)++] = strdup(path);
    }
    return out;
}

static void free_paths(char **paths, int n)
{
    for (int k = 0; k < n; ++k) free(paths[k]);
    free(paths);
}

static void deliver(struct nav *d, int32_t message, uint32_t param, int action)
{
    if (!d->event_proc) return;
    uint32_t rec = gcalloc(1, CB_SIZE);
    gw16(rec, 1);
    gw32(rec + 2, d->ref);
    memcpy(g2h(rec + 10), d->custom, 8);
    gw32(rec + 26, param);
    gw16(rec + 30, (uint16_t)-1);
    gw32(rec + 32, (uint32_t)action);
    uint32_t args[3] = {(uint32_t)message, rec, d->client_data};
    cpu_call(d->event_proc, args, 3);
    if (message == M_CUSTOMIZE) memcpy(d->custom, g2h(rec + 10), 8);
    gfree(rec);
}

static void msg(struct nav *d, int32_t message, uint32_t param)
{
    if (d->state == S_RUNNING) deliver(d, message, param, A_NONE);
}

static void msg_paths(struct nav *d, int32_t message, char **paths, int n, int list)
{
    if (d->state != S_RUNNING || !d->event_proc) return;
    uint32_t desc = new_desc(list ? path_list(paths, n, 0) : (n ? fsref_record(paths[0]) : NULL));
    deliver(d, message, desc, A_NONE);
    free_desc(desc);
}

static void msg_location(struct nav *d, int32_t message, int list)
{
    char *loc = d->location;
    msg_paths(d, message, &loc, 1, list);
}

static void msg_popup(struct nav *d)
{
    if (d->state != S_RUNNING || !d->event_proc) return;
    uint32_t spec = gcalloc(1, SPEC_SIZE);
    memcpy(g2h(spec), d->popup, SPEC_SIZE);
    deliver(d, M_POPUP, spec, A_NONE);
    gfree(spec);
}

static void hide(struct nav *d)
{
    if (!d->panel) return;
    if ([d->panel isKindOfClass:[NSWindow class]]) [(NSWindow *)d->panel orderOut:nil];
}

static void stop_waiting(struct nav *d)
{
    if (!d->waiting) return;
    panel_waiter_remove(&d->waiter);
    d->waiting = 0;
}

static void finish(struct nav *d, int action)
{
    if (d->state != S_RUNNING) return;
    d->state = S_ENDED;
    stop_waiting(d);
    hide(d);
    if (action >= 0) {
        d->action = action;
        d->has_action = 1;
        deliver(d, M_USERACTION, 0, action);
    }
    deliver(d, M_TERMINATE, 0, action >= 0 ? action : A_NONE);
}

static void nav_cancel(struct nav *d)
{
    if (d->state != S_RUNNING) return;
    if (is_file_kind(d->kind)) {
        msg(d, M_CANCEL, 0);
        if (d->state != S_RUNNING) return;
        hide(d);
    }
    finish(d, A_CANCEL);
}

static int accepting_action(int kind)
{
    switch (kind) {
    case K_GETFILE: return A_OPEN;
    case K_PUTFILE: return A_SAVEAS;
    case K_NEWFOLDER: return A_NEWFOLDER;
    default: return A_CHOOSE;
    }
}

static uint32_t blocking_state(int kind)
{
    switch (kind) {
    case K_GETFILE: return ST_DONTOPEN;
    case K_PUTFILE: return ST_DONTSAVE;
    case K_NEWFOLDER: return ST_DONTNEWFOLDER;
    default: return ST_DONTCHOOSE;
    }
}

static void cf_utf8(CFStringRef s, char *out, size_t size)
{
    out[0] = 0;
    if (s && !CFStringGetFileSystemRepresentation(s, out, (CFIndex)size)) out[0] = 0;
}

static void save_path(const struct nav *d, char *out, size_t size)
{
    char name[PATH_MAX];
    cf_utf8(d->save_name, name, sizeof(name));
    s32_join(out, size, d->location, name);
}

static void set_save_name(struct nav *d, CFStringRef name)
{
    CFStringRef copy = name ? CFStringCreateCopy(NULL, name) : NULL;
    if (d->save_name) CFRelease(d->save_name);
    d->save_name = (CFMutableStringRef)copy;
}

static int nav_accept(struct nav *d)
{
    if (d->kind == K_PUTFILE || d->kind == K_NEWFOLDER) msg_location(d, M_OPENSELECTION, 1);
    else msg_paths(d, M_OPENSELECTION, d->sel, d->nsel, 1);
    if (d->state != S_RUNNING) return 1;
    if (d->action_state & blocking_state(d->kind)) return 0;
    if (d->kind == K_NEWFOLDER) {
        char path[PATH_MAX];
        save_path(d, path, sizeof(path));
        if (!d->save_name || !CFStringGetLength(d->save_name) || mkdir(path, 0777) != 0) {
            s32_debug("navigation services: cannot create the folder %s", path);
            return 0;
        }
        char *p = path;
        set_selection(d, &p, 1);
    }
    msg(d, M_ACCEPT, 0);
    if (d->state != S_RUNNING) return 1;
    finish(d, accepting_action(d->kind));
    return 1;
}

static int invisible(const char *path)
{
    const char *base = s32_base_name(path);
    if (base[0] == '.') return 1;
    uint8_t finder[32];
    return s32_finder_info_read(path, finder) && (finder[8] & 0x40);
}

static CFStringRef copy_uti(const char *path, int dir)
{
    const char *base = s32_base_name(path), *dot = strrchr(base, '.');
    CFStringRef uti = NULL;
    if (dot && dot != base && dot[1]) {
        CFStringRef ext = CFStringCreateWithCString(NULL, dot + 1, kCFStringEncodingUTF8);
        if (ext) {
            uti = UTTypeCreatePreferredIdentifierForTag(kUTTagClassFilenameExtension, ext,
                                                        dir ? kUTTypePackage : kUTTypeData);
            CFRelease(ext);
        }
    }
    uint8_t finder[32];
    if ((!uti || UTTypeIsDynamic(uti)) && !dir && s32_finder_info_read(path, finder) && finder[0]) {
        char tag[5] = {(char)finder[0], (char)finder[1], (char)finder[2], (char)finder[3], 0};
        CFStringRef t = CFStringCreateWithCString(NULL, tag, kCFStringEncodingMacRoman);
        CFStringRef by_type = t ? UTTypeCreatePreferredIdentifierForTag(kUTTagClassOSType, t, kUTTypeData) : NULL;
        if (t) CFRelease(t);
        if (by_type && !UTTypeIsDynamic(by_type)) {
            if (uti) CFRelease(uti);
            uti = by_type;
        } else if (by_type) {
            CFRelease(by_type);
        }
    }
    return uti;
}

static OSType file_ostype(const char *path, int dir)
{
    uint8_t finder[32];
    if (!dir && s32_finder_info_read(path, finder) && (finder[0] | finder[1] | finder[2] | finder[3]))
        return (OSType)finder[0] << 24 | (OSType)finder[1] << 16 | (OSType)finder[2] << 8 | finder[3];
    CFStringRef uti = copy_uti(path, dir);
    CFStringRef tag = uti ? UTTypeCopyPreferredTagWithClass(uti, kUTTagClassOSType) : NULL;
    OSType t = 0;
    if (tag) {
        t = UTGetOSTypeFromString(tag);
        CFRelease(tag);
    }
    if (uti) CFRelease(uti);
    return t;
}

static int type_ok(const struct nav *d, const char *path, int dir)
{
    if (d->has_utis) {
        CFStringRef uti = copy_uti(path, dir);
        int ok = 0;
        for (CFIndex k = 0; uti && d->utis && k < CFArrayGetCount(d->utis) && !ok; ++k) {
            CFTypeRef want = CFArrayGetValueAtIndex(d->utis, k);
            ok = want && CFGetTypeID(want) == CFStringGetTypeID() && UTTypeConformsTo(uti, want);
        }
        if (uti) CFRelease(uti);
        return ok;
    }
    if (!d->ntypes) return 1;
    OSType t = file_ostype(path, dir);
    for (int k = 0; k < d->ntypes; ++k) {
        if (d->types[k] == t) return 1;
    }
    return 0;
}

static uint32_t count_entries(const char *path)
{
    DIR *dir = opendir(path);
    uint32_t n = 0;
    if (!dir) return 0;
    for (struct dirent *e; (e = readdir(dir));) {
        if (strcmp(e->d_name, ".") && strcmp(e->d_name, "..")) ++n;
    }
    closedir(dir);
    return n;
}

static void fill_info(const char *path, const struct stat *st, int folder, int visible, uint32_t info)
{
    uint8_t finder[32];
    memset(finder, 0, sizeof(finder));
    s32_finder_info_read(path, finder);
    gw16(info, 1);
    gw8(info + 2, (uint8_t)folder);
    gw8(info + 3, (uint8_t)visible);
    gw32(info + 4, s32_mac_seconds(st->st_birthtimespec.tv_sec));
    gw32(info + 8, s32_mac_seconds(st->st_mtimespec.tv_sec));
    if (!folder) {
        gw8(info + 12, (uint8_t)s32_is_locked(st));
        gw32(info + 16, (uint32_t)st->st_size);
        gw32(info + 20, (uint32_t)s32_resource_fork_size(path));
        s32_swap_fields(g2h(info + 24), finder, "442222");
        s32_swap_fields(g2h(info + 40), finder + 16, "2222224");
    } else {
        gw8(info + 15, access(path, R_OK) == 0);
        gw8(info + 16, access(path, W_OK) == 0);
        gw32(info + 18, count_entries(path));
        s32_swap_fields(g2h(info + 22), finder, "22222222");
        s32_swap_fields(g2h(info + 38), finder + 16, "224224");
    }
}

static int enabled(struct nav *d, const char *path, int call_filter)
{
    struct stat st;
    if (stat(path, &st) != 0) return 0;
    int dir = S_ISDIR(st.st_mode);
    int as_file = !dir || (!(d->flags & F_OPENPACKAGES) && is_package(path));
    switch (d->kind) {
    case K_GETFILE:
    case K_CHOOSEFILE:
        if (!as_file) return 0;
        break;
    case K_CHOOSEFOLDER:
        if (as_file) return 0;
        break;
    case K_CHOOSEVOLUME: {
        char canonical[PATH_MAX], parent[PATH_MAX];
        s32_canonical(path, canonical, sizeof(canonical));
        s32_parent_path(canonical, parent, sizeof(parent));
        if (strcmp(canonical, "/") && strcmp(parent, "/Volumes")) return 0;
        break;
    }
    case K_CHOOSEOBJECT: break;
    default:
        if (!dir) return 0;
    }
    int visible = !invisible(path);
    if (!visible && !(d->flags & F_INVISIBLE)) return 0;
    if (as_file && (d->kind == K_GETFILE || d->kind == K_CHOOSEFILE || d->kind == K_CHOOSEOBJECT) &&
        !type_ok(d, path, dir))
        return 0;
    if (!call_filter || !d->filter_proc) return 1;
    uint32_t item = new_desc(fsref_record(path));
    uint32_t info = gcalloc(1, INFO_SIZE);
    fill_info(path, &st, !as_file, visible, info);
    uint32_t args[4] = {item, info, d->client_data, 0};
    int ok = (uint8_t)cpu_call(d->filter_proc, args, 4) != 0;
    gfree(info);
    free_desc(item);
    return ok;
}

static void choose_paths(struct nav *d, char **paths, int n)
{
    if (d->kind == K_PUTFILE || d->kind == K_NEWFOLDER) {
        char canonical[PATH_MAX], parent[PATH_MAX];
        s32_canonical(paths[0], canonical, sizeof(canonical));
        s32_parent_path(canonical, parent, sizeof(parent));
        if (!is_dir(parent) || !enabled(d, parent, 0)) {
            s32_debug("navigation services: %s is not a folder to save in", parent);
            nav_cancel(d);
            return;
        }
        strlcpy(d->location, parent, sizeof(d->location));
        CFStringRef name = CFStringCreateWithFileSystemRepresentation(NULL, s32_base_name(canonical));
        set_save_name(d, name);
        if (name) CFRelease(name);
        nav_accept(d);
        return;
    }
    char **ok = calloc((size_t)n + 1, sizeof(char *));
    int m = 0;
    for (int k = 0; k < n; ++k) {
        char canonical[PATH_MAX];
        s32_canonical(paths[k], canonical, sizeof(canonical));
        if (enabled(d, canonical, 1)) ok[m++] = strdup(canonical);
        if (d->state != S_RUNNING) {
            free_paths(ok, m);
            return;
        }
    }
    int keep = m && !takes_several(d) ? 1 : m;
    if (!keep) {
        free_paths(ok, m);
        nav_cancel(d);
        return;
    }
    if (!same_selection(d, ok, keep)) {
        set_selection(d, ok, keep);
        msg_paths(d, M_SELECTENTRY, d->sel, d->nsel, 1);
    }
    free_paths(ok, m);
    if (d->state == S_RUNNING) nav_accept(d);
}

static int ask_action(const struct nav *d, int answer)
{
    switch (d->kind) {
    case K_ASKSAVE:
        if (answer == PANEL_SAVE || answer == PANEL_OK) return A_SAVECHANGES;
        if (answer == PANEL_DONTSAVE) return A_DONTSAVE;
        break;
    case K_ASKDISCARD:
        if (answer == PANEL_DISCARD || answer == PANEL_OK) return A_DISCARD;
        break;
    case K_ASKREVIEW:
        if (answer == PANEL_REVIEW || answer == PANEL_OK) return A_REVIEW;
        if (answer == PANEL_DISCARD) return A_DISCARDDOCS;
        break;
    }
    return answer == PANEL_CANCEL ? A_CANCEL : -1;
}

static int needs_selection(const struct nav *d) { return d->kind != K_PUTFILE && d->kind != K_NEWFOLDER; }

static int32_t control_accept(struct nav *d)
{
    if (!is_file_kind(d->kind)) {
        finish(d, ask_action(d, PANEL_OK));
        return noErr;
    }
    if (needs_selection(d) && !d->nsel) {
        if (d->kind != K_CHOOSEFOLDER) return E_FAILED;
        char *loc = d->location;
        set_selection(d, &loc, 1);
    }
    nav_accept(d);
    return noErr;
}

static void apply_answer(struct nav *d, struct panel_answer *a)
{
    if (d->state != S_RUNNING) return;
    if (!is_file_kind(d->kind)) {
        int action = ask_action(d, a->kind);
        if (action < 0) {
            panel_unfit(kind_name(d->kind), a);
            action = A_CANCEL;
        }
        finish(d, action);
        return;
    }
    switch (a->kind) {
    case PANEL_CANCEL: nav_cancel(d); break;
    case PANEL_PATHS: choose_paths(d, a->paths, a->count); break;
    case PANEL_OK:
        if (control_accept(d) != noErr) {
            panel_unfit(kind_name(d->kind), a);
            nav_cancel(d);
        }
        break;
    default:
        panel_unfit(kind_name(d->kind), a);
        nav_cancel(d);
    }
}

static void pump_carbon(double wait) { carbon_pump(wait); }

static void send_updates(struct nav *d)
{
    uint32_t windows[64];
    int n = carbon_windows_needing_update(windows, 64);
    for (int k = 0; k < n && d->state == S_RUNNING; ++k) {
        uint32_t ev = gcalloc(1, 16);
        gw16(ev, 6);
        gw32(ev + 2, windows[k]);
        gw32(ev + 6, (uint32_t)(CFAbsoluteTimeGetCurrent() * 60));
        msg(d, M_EVENT, ev);
        gfree(ev);
    }
}

static void begin(struct nav *d)
{
    if (is_file_kind(d->kind)) {
        for (int round = 0; round < 8 && d->state == S_RUNNING; ++round) {
            int16_t before[4];
            memcpy(before, d->custom, sizeof(before));
            msg(d, M_CUSTOMIZE, 0);
            if (!memcmp(before, d->custom, sizeof(before))) break;
        }
    }
    msg(d, M_START, 0);
    if ((d->kind == K_GETFILE || d->kind == K_PUTFILE) && !(d->flags & F_NOTYPEPOPUP)) msg_popup(d);
}

static void run_modal_headless(struct nav *d)
{
    while (d->state == S_RUNNING) {
        struct panel_answer a;
        if (!panel_next(kind_name(d->kind), &a, pump_carbon)) {
            if (d->kind < K_ASKSAVE) nav_cancel(d);
            else finish(d, A_CANCEL);
            break;
        }
        apply_answer(d, &a);
        panel_free(&a);
    }
}

static void enqueue(struct nav *d)
{
    if (d->queued) return;
    d->queued = 1;
    [d->obj retain];
    struct nav **p = &queue_first;
    while (*p) p = &(*p)->queue_next;
    d->queue_next = NULL;
    *p = d;
}

static void script_answered(struct panel_waiter *w)
{
    struct nav *d = w->context;
    d->waiting = 0;
    if (d->has_pending) panel_free(&d->pending);
    d->pending = w->answer;
    d->has_pending = 1;
    memset(&w->answer, 0, sizeof(w->answer));
    enqueue(d);
}

static void sheet_step(struct nav *d)
{
    while (d->state == S_RUNNING) {
        struct panel_answer a;
        if (d->has_pending) {
            a = d->pending;
            d->has_pending = 0;
        } else if (d->panel) {
            return;
        } else if (!panel_take(kind_name(d->kind), &a)) {
            if (s32_headless() && panel_script_pending()) {
                if (!d->waiting) {
                    memset(&d->waiter, 0, sizeof(d->waiter));
                    d->waiter.kind = kind_name(d->kind);
                    d->waiter.answered = script_answered;
                    d->waiter.context = d;
                    panel_waiter_add(&d->waiter);
                    d->waiting = 1;
                }
                return;
            }
            if (d->kind < K_ASKSAVE) nav_cancel(d);
            else finish(d, A_CANCEL);
            return;
        }
        apply_answer(d, &a);
        panel_free(&a);
    }
}

static void run_queue(void)
{
    while (queue_first) {
        struct nav *d = queue_first;
        queue_first = d->queue_next;
        d->queued = 0;
        S32NavDialog *obj = d->obj;
        sheet_step(d);
        [obj release];
    }
}

static void ensure_hook(void)
{
    static int installed;
    if (!installed++) carbon_add_dispatch_hook(run_queue);
}

@interface S32NavDelegate : NSObject <NSOpenSavePanelDelegate> {
@public
    struct nav *d;
}
@end

@implementation S32NavDelegate
- (BOOL)panel:(id)sender shouldEnableURL:(NSURL *)url
{
    return d && [url isFileURL] && enabled(d, [[url path] fileSystemRepresentation], 1);
}
@end

static NSString *ask_text(struct nav *d)
{
    NSString *name = d->save_name ? (NSString *)d->save_name : @"Untitled";
    if (d->kind == K_ASKSAVE) {
        return [NSString stringWithFormat:d->ask_action == 2 ? @"Do you want to save the changes you made in the document “%@” before quitting?"
                                                              : @"Do you want to save the changes you made in the document “%@”?",
                                          name];
    }
    if (d->kind == K_ASKDISCARD) return [NSString stringWithFormat:@"Discard changes to “%@”?", name];
    if (d->doc_count)
        return [NSString stringWithFormat:@"You have %u documents with unsaved changes. Do you want to review these changes before quitting?",
                                          d->doc_count];
    return @"You have documents with unsaved changes. Do you want to review these changes before quitting?";
}

static id make_panel(struct nav *d)
{
    carbon_ui_ensure_app();
    if (!is_file_kind(d->kind)) {
        NSAlert *alert = [[NSAlert alloc] init];
        [alert setMessageText:d->message ? (NSString *)d->message : ask_text(d)];
        if (d->kind == K_ASKSAVE) {
            [alert setInformativeText:@"Your changes will be lost if you don't save them."];
            [alert addButtonWithTitle:@"Save"];
            [alert addButtonWithTitle:@"Cancel"];
            [alert addButtonWithTitle:@"Don't Save"];
        } else if (d->kind == K_ASKDISCARD) {
            [alert addButtonWithTitle:@"Discard"];
            [alert addButtonWithTitle:@"Cancel"];
        } else {
            [alert addButtonWithTitle:@"Review Changes…"];
            [alert addButtonWithTitle:@"Cancel"];
            [alert addButtonWithTitle:@"Discard Changes"];
        }
        return alert;
    }
    NSSavePanel *panel;
    NSString *title = nil;
    if (d->kind == K_PUTFILE || d->kind == K_NEWFOLDER) {
        panel = [NSSavePanel savePanel];
        [panel setCanCreateDirectories:YES];
        if (d->save_name) [panel setNameFieldStringValue:(NSString *)d->save_name];
        if (d->kind == K_NEWFOLDER) {
            title = @"New Folder";
            [panel setPrompt:@"Create"];
        } else {
            title = @"Save";
            [panel setExtensionHidden:d->ext_hidden];
        }
    } else {
        NSOpenPanel *open = [NSOpenPanel openPanel];
        panel = open;
        [open setCanChooseFiles:d->kind != K_CHOOSEFOLDER && d->kind != K_CHOOSEVOLUME];
        [open setCanChooseDirectories:d->kind == K_CHOOSEFOLDER || d->kind == K_CHOOSEVOLUME || d->kind == K_CHOOSEOBJECT];
        [open setAllowsMultipleSelection:takes_several(d)];
        [open setResolvesAliases:!(d->flags & F_DONTRESOLVE)];
        [open setTreatsFilePackagesAsDirectories:(d->flags & F_OPENPACKAGES) != 0];
        [open setCanCreateDirectories:d->kind == K_CHOOSEFOLDER];
        static NSString *titles[] = {@"Open", @"Choose a File", @"Choose a Folder", @"Choose a Volume", @"Choose"};
        title = titles[d->kind];
        S32NavDelegate *delegate = [[S32NavDelegate alloc] init];
        delegate->d = d;
        [open setDelegate:delegate];
    }
    [panel setShowsHiddenFiles:(d->flags & F_INVISIBLE) != 0];
    NSString *dir = d->kind == K_CHOOSEVOLUME ? @"/Volumes" : [NSString stringWithUTF8String:d->location];
    [panel setDirectoryURL:[NSURL fileURLWithPath:dir isDirectory:YES]];
    [panel setTitle:d->title ? (NSString *)d->title : title];
    if (d->action_label) [panel setPrompt:(NSString *)d->action_label];
    if (d->message) [panel setMessage:(NSString *)d->message];
    if (d->client_name)
        [panel setFrameAutosaveName:[NSString stringWithFormat:@"NavServices-%@-%d-%u", (NSString *)d->client_name, d->kind,
                                                               d->pref_key]];
    if (d->location_v != -1 || d->location_h != -1) {
        NSPoint top = carbon_global_to_screen(d->location_h, d->location_v);
        [panel setFrameTopLeftPoint:top];
    }
    return [panel retain];
}

static void answer_from_panel(struct nav *d, id panel, NSInteger code, struct panel_answer *a)
{
    memset(a, 0, sizeof(*a));
    a->kind = PANEL_CANCEL;
    if (!is_file_kind(d->kind)) {
        static const int save[] = {PANEL_SAVE, PANEL_CANCEL, PANEL_DONTSAVE}, discard[] = {PANEL_DISCARD, PANEL_CANCEL},
                         review[] = {PANEL_REVIEW, PANEL_CANCEL, PANEL_DISCARD};
        long k = (long)(code - NSAlertFirstButtonReturn);
        if (k >= 0 && k < 3 && (d->kind != K_ASKDISCARD || k < 2))
            a->kind = d->kind == K_ASKSAVE ? save[k] : d->kind == K_ASKDISCARD ? discard[k] : review[k];
        return;
    }
    if (code != NSModalResponseOK) return;
    NSArray *urls = [panel isKindOfClass:[NSOpenPanel class]] ? [(NSOpenPanel *)panel URLs]
                                                               : ([(NSSavePanel *)panel URL] ? @[[(NSSavePanel *)panel URL]] : @[]);
    if ([panel isKindOfClass:[NSSavePanel class]] && d->kind == K_PUTFILE) d->ext_hidden = [(NSSavePanel *)panel isExtensionHidden];
    a->paths = calloc([urls count] + 1, sizeof(char *));
    for (NSURL *url in urls) {
        if ([url isFileURL]) a->paths[a->count++] = strdup([[url path] fileSystemRepresentation]);
    }
    a->kind = a->count ? PANEL_PATHS : PANEL_CANCEL;
}

static void window_answered(struct panel_waiter *w)
{
    struct nav *d = w->context;
    script_answered(w);
    if (!d->panel) return;
    if ([d->panel isKindOfClass:[NSAlert class]]) {
        NSWindow *window = [(NSAlert *)d->panel window];
        if ([window sheetParent]) [[window sheetParent] endSheet:window returnCode:NSModalResponseAbort];
        else [NSApp abortModal];
    } else {
        [(NSSavePanel *)d->panel cancel:nil];
    }
}

static void watch_script(struct nav *d)
{
    if (d->waiting || !panel_script_pending()) return;
    memset(&d->waiter, 0, sizeof(d->waiter));
    d->waiter.kind = kind_name(d->kind);
    d->waiter.answered = window_answered;
    d->waiter.context = d;
    panel_waiter_add(&d->waiter);
    d->waiting = 1;
}

static void run_modal_window(struct nav *d)
{
    while (d->state == S_RUNNING) {
        struct panel_answer a;
        if (panel_take(kind_name(d->kind), &a)) {
            apply_answer(d, &a);
            panel_free(&a);
            continue;
        }
        if (!d->panel) d->panel = make_panel(d);
        watch_script(d);
        NSInteger code = [d->panel runModal];
        stop_waiting(d);
        if (d->has_pending) {
            a = d->pending;
            d->has_pending = 0;
        } else {
            answer_from_panel(d, d->panel, code, &a);
        }
        apply_answer(d, &a);
        panel_free(&a);
    }
}

static void begin_window_sheet(struct nav *d)
{
    struct cwindow *parent = d->modality == MOD_WINDOW ? carbon_window(d->parent) : NULL;
    if (!d->has_pending && panel_take(kind_name(d->kind), &d->pending)) {
        d->has_pending = 1;
        enqueue(d);
        return;
    }
    if (!d->panel) d->panel = make_panel(d);
    S32NavDialog *obj = [d->obj retain];
    id panel = d->panel;
    void (^done)(NSModalResponse) = ^(NSModalResponse code) {
        struct nav *n = obj->nav;
        if (n && n->state == S_RUNNING) {
            stop_waiting(n);
            if (!n->has_pending) {
                answer_from_panel(n, panel, code, &n->pending);
                n->has_pending = 1;
            }
            enqueue(n);
        }
        [obj release];
    };
    watch_script(d);
    if ([panel isKindOfClass:[NSAlert class]]) {
        if (parent && parent->ns) {
            [(NSAlert *)panel beginSheetModalForWindow:parent->ns completionHandler:done];
        } else {
            done([(NSAlert *)panel runModal]);
        }
    } else if (parent && parent->ns) {
        [(NSSavePanel *)panel beginSheetModalForWindow:parent->ns completionHandler:done];
    } else {
        [(NSSavePanel *)panel beginWithCompletionHandler:done];
    }
}

static CFStringRef guest_string(uint32_t ref)
{
    CFTypeRef s = ref ? s32_cf_from_guest(ref) : NULL;
    return s && CFGetTypeID(s) == CFStringGetTypeID() ? CFRetain(s) : NULL;
}

static CFStringRef pascal_string(uint32_t p)
{
    if (!p || !gr8(p)) return NULL;
    uint8_t text[256];
    s32_pascal_from_guest(p, text);
    return CFStringCreateWithPascalString(NULL, text, kCFStringEncodingMacRoman);
}

static int has_extension(CFStringRef name)
{
    if (!name) return 0;
    CFRange dot = CFStringFind(name, CFSTR("."), kCFCompareBackwards);
    return dot.location != kCFNotFound && dot.location > 0 && dot.location < CFStringGetLength(name) - 1;
}

static void set_popup(struct nav *d, OSType creator, OSType type, const char *name)
{
    memset(d->popup, 0, sizeof(d->popup));
    memcpy(d->popup + 2, &creator, 4);
    memcpy(d->popup + 6, &type, 4);
    size_t n = strlen(name);
    if (n > 255) n = 255;
    d->popup[10] = (uint8_t)n;
    memcpy(d->popup + 11, name, n);
}

static void put_popup(struct nav *d)
{
    char name[256] = "Document";
    char tag[5] = {(char)(d->file_type >> 24), (char)(d->file_type >> 16), (char)(d->file_type >> 8), (char)d->file_type, 0};
    CFStringRef t = CFStringCreateWithCString(NULL, tag, kCFStringEncodingMacRoman);
    CFStringRef uti = t ? UTTypeCreatePreferredIdentifierForTag(kUTTagClassOSType, t, NULL) : NULL;
    CFStringRef kind = uti && !UTTypeIsDynamic(uti) ? UTTypeCopyDescription(uti) : NULL;
    if (kind && !CFStringGetCString(kind, name, sizeof(name), kCFStringEncodingMacRoman)) strlcpy(name, "Document", sizeof(name));
    if (kind) CFRelease(kind);
    if (uti) CFRelease(uti);
    if (t) CFRelease(t);
    set_popup(d, d->file_creator, d->file_type, name);
}

static struct nav *new_dialog(int kind)
{
    struct nav *d = calloc(1, sizeof(*d));
    S32NavDialog *obj = [[S32NavDialog alloc] init];
    obj->nav = d;
    d->obj = obj;
    d->kind = kind;
    d->flags = F_DEFAULTS;
    d->modality = MOD_APP;
    d->location_v = d->location_h = -1;
    default_location(d->location, sizeof(d->location));
    d->ref = s32_cf_to_guest(obj);
    d->next = dialogs;
    dialogs = d;
    return d;
}

static void take_types(struct nav *d, uint32_t handle)
{
    uint32_t p = handle ? gr32(handle) : 0;
    if (!p) return;
    uint16_t n = gr16(p + 6);
    d->types = calloc(n ? n : 1, sizeof(OSType));
    for (uint16_t k = 0; k < n; ++k) d->types[k] = gr32(p + 8 + 4u * k);
    d->ntypes = n;
}

static void finish_setup(struct nav *d)
{
    if (d->kind == K_GETFILE)
        set_popup(d, 0, (d->flags & F_ALLREADABLE) ? 1 : 0,
                  (d->flags & F_ALLREADABLE) ? "All Readable Documents" : "All Documents");
    else if (d->kind == K_PUTFILE)
        put_popup(d);
    d->ext_hidden = d->kind == K_PUTFILE && (d->flags & F_PRESERVEEXT) && has_extension(d->save_name);
}

static OSStatus create(int kind, uint32_t options, uint32_t event_proc, uint32_t out, struct nav **made)
{
    *made = NULL;
    if (!out) return paramErr;
    gw32(out, 0);
    uint32_t modality = MOD_APP, parent = 0, save_name = 0;
    if (options) {
        modality = gr32(options + 42);
        parent = gr32(options + 46);
        save_name = gr32(options + 26);
    }
    if (modality == MOD_WINDOW && !carbon_window(parent)) modality = MOD_APP;
    if (kind == K_ASKDISCARD && !guest_string(save_name)) return paramErr;
    if (!options && kind >= K_ASKSAVE) return paramErr;
    struct nav *d = new_dialog(kind);
    d->event_proc = event_proc;
    if (options) {
        d->flags = gr32(options + 2);
        d->location_v = (int16_t)gr16(options + 6);
        d->location_h = (int16_t)gr16(options + 8);
        d->client_name = guest_string(gr32(options + 10));
        d->title = guest_string(gr32(options + 14));
        d->action_label = guest_string(gr32(options + 18));
        d->cancel_label = guest_string(gr32(options + 22));
        CFStringRef name = guest_string(save_name);
        if (!name && kind == K_PUTFILE) name = CFRetain(CFSTR("untitled"));
        set_save_name(d, name);
        if (name) CFRelease(name);
        d->message = guest_string(gr32(options + 30));
        d->pref_key = gr32(options + 34);
        CFTypeRef popup = gr32(options + 38) ? s32_cf_from_guest(gr32(options + 38)) : NULL;
        if (popup && CFGetTypeID(popup) == CFArrayGetTypeID()) d->popup_ext = CFArrayCreateCopy(NULL, popup);
        d->modality = modality;
        d->parent = parent;
    }
    *made = d;
    gw32(out, d->ref);
    return noErr;
}

static OSStatus after_create(struct gcall *c, OSStatus e, struct nav *d)
{
    if (d) finish_setup(d);
    R32(c, (uint32_t)e);
    return e;
}

BRIDGE(b_NavCreateGetFileDialog)
{
    struct nav *d;
    OSStatus e = create(K_GETFILE, A(c, 0), A(c, 2), A(c, 6), &d);
    if (d) {
        take_types(d, A(c, 1));
        d->preview_proc = A(c, 3);
        d->filter_proc = A(c, 4);
        d->client_data = A(c, 5);
    }
    after_create(c, e, d);
}

BRIDGE(b_NavCreateChooseFileDialog)
{
    struct nav *d;
    OSStatus e = create(K_CHOOSEFILE, A(c, 0), A(c, 2), A(c, 6), &d);
    if (d) {
        take_types(d, A(c, 1));
        d->preview_proc = A(c, 3);
        d->filter_proc = A(c, 4);
        d->client_data = A(c, 5);
    }
    after_create(c, e, d);
}

static void choose_dialog(struct gcall *c, int kind)
{
    struct nav *d;
    OSStatus e = create(kind, A(c, 0), A(c, 1), A(c, 4), &d);
    if (d) {
        d->filter_proc = A(c, 2);
        d->client_data = A(c, 3);
    }
    after_create(c, e, d);
}

BRIDGE(b_NavCreateChooseFolderDialog) { choose_dialog(c, K_CHOOSEFOLDER); }
BRIDGE(b_NavCreateChooseVolumeDialog) { choose_dialog(c, K_CHOOSEVOLUME); }

BRIDGE(b_NavCreateChooseObjectDialog)
{
    struct nav *d;
    OSStatus e = create(K_CHOOSEOBJECT, A(c, 0), A(c, 1), A(c, 5), &d);
    if (d) {
        d->preview_proc = A(c, 2);
        d->filter_proc = A(c, 3);
        d->client_data = A(c, 4);
    }
    after_create(c, e, d);
}

BRIDGE(b_NavCreatePutFileDialog)
{
    struct nav *d;
    OSStatus e = create(K_PUTFILE, A(c, 0), A(c, 3), A(c, 5), &d);
    if (d) {
        d->file_type = A(c, 1);
        d->file_creator = A(c, 2);
        d->client_data = A(c, 4);
    }
    after_create(c, e, d);
}

BRIDGE(b_NavCreateNewFolderDialog)
{
    struct nav *d;
    OSStatus e = create(K_NEWFOLDER, A(c, 0), A(c, 1), A(c, 3), &d);
    if (d) d->client_data = A(c, 2);
    after_create(c, e, d);
}

BRIDGE(b_NavCreateAskSaveChangesDialog)
{
    struct nav *d;
    OSStatus e = create(K_ASKSAVE, A(c, 0), A(c, 2), A(c, 4), &d);
    if (d) {
        d->ask_action = A(c, 1);
        d->client_data = A(c, 3);
    }
    after_create(c, e, d);
}

BRIDGE(b_NavCreateAskDiscardChangesDialog)
{
    struct nav *d;
    OSStatus e = create(K_ASKDISCARD, A(c, 0), A(c, 1), A(c, 3), &d);
    if (d) d->client_data = A(c, 2);
    after_create(c, e, d);
}

BRIDGE(b_NavCreateAskReviewDocumentsDialog)
{
    struct nav *d;
    OSStatus e = create(K_ASKREVIEW, A(c, 0), A(c, 2), A(c, 4), &d);
    if (d) {
        d->doc_count = A(c, 1);
        d->client_data = A(c, 3);
    }
    after_create(c, e, d);
}

static OSStatus run_dialog(struct nav *d)
{
    S32NavDialog *obj = [d->obj retain];
    d->state = S_RUNNING;
    if ((d->flags & F_SELECTDEFAULT) && !d->nsel && is_file_kind(d->kind)) {
        char *loc = d->location;
        set_selection(d, &loc, 1);
    }
    begin(d);
    int modal = d->modality == MOD_APP || d->modality == MOD_SYSTEM;
    if (d->state == S_RUNNING) {
        if (modal) {
            send_updates(d);
            if (d->state == S_RUNNING) {
                if (s32_headless()) run_modal_headless(d);
                else run_modal_window(d);
            }
        } else {
            ensure_hook();
            if (s32_headless()) enqueue(d);
            else begin_window_sheet(d);
        }
    }
    OSStatus result = modal && d->has_action && d->action == A_CANCEL ? userCanceledErr : noErr;
    [obj release];
    return result;
}

BRIDGE(b_NavDialogRun)
{
    struct nav *d = nav_of(A(c, 0));
    if (!d) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    if (d->state != S_CREATED) {
        R32(c, (uint32_t)E_WRONG_STATE);
        return;
    }
    R32(c, (uint32_t)run_dialog(d));
}

BRIDGE(b_NavDialogDispose)
{
    struct nav *d = nav_of(A(c, 0));
    if (!d) return;
    S32NavDialog *obj = d->obj;
    if (d->state == S_RUNNING) {
        [obj retain];
        finish(d, -1);
        [obj release];
    }
    [obj release];
}

BRIDGE(b_NavDialogGetWindow) { R32(c, 0); }

BRIDGE(b_NavDialogGetUserAction)
{
    struct nav *d = nav_of(A(c, 0));
    R32(c, d && d->has_action ? (uint32_t)d->action : A_NONE);
}

static void fill_reply(struct nav *d, uint32_t r, int fss)
{
    memset(g2h(r), 0, R_SIZE);
    gw16(r, 2);
    int valid = d->has_action && is_file_kind(d->kind) && d->action == accepting_action(d->kind);
    gw8(r + 2, (uint8_t)valid);
    struct ae_record *list;
    if (!valid) {
        gw32(r + 6, typeNull);
        return;
    }
    if (d->kind == K_PUTFILE) {
        char path[PATH_MAX];
        save_path(d, path, sizeof(path));
        gw8(r + 3, access(path, F_OK) == 0);
        char *one = fss ? path : d->location;
        list = path_list(&one, 1, fss);
        if (!fss && d->save_name) gw32(r + 24, s32_cf_to_guest(CFStringCreateCopy(NULL, d->save_name)));
        if (d->flags & F_PRESERVEEXT) gw8(r + 28, (uint8_t)(d->ext_hidden && has_extension(d->save_name)));
    } else {
        list = path_list(d->sel, d->nsel, fss);
    }
    ae_store(r + 6, list);
}

BRIDGE(b_NavDialogGetReply)
{
    struct nav *d = nav_of(A(c, 0));
    if (!d || !A(c, 1)) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    fill_reply(d, A(c, 1), 0);
    R32(c, noErr);
}

BRIDGE(b_NavDisposeReply)
{
    uint32_t r = A(c, 0);
    if (!r) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    dispose_desc(r + 6);
    uint32_t name = gr32(r + 24);
    if (name) {
        CFTypeRef s = s32_cf_from_guest(name);
        if (s) CFRelease(s);
        gw32(r + 24, 0);
    }
    R32(c, noErr);
}

BRIDGE(b_NavCompleteSave)
{
    uint32_t r = A(c, 0);
    struct ae_record *list = r ? s32_ae_desc_record(r + 6) : NULL;
    if (!list || list->kind != AE_LIST || !list->count) {
        R32(c, (uint32_t)(!r ? paramErr : !list || list->kind != AE_LIST ? errAEWrongDataType : errAEDescNotFound));
        return;
    }
    uint32_t name = gr32(r + 24);
    char dir[PATH_MAX], file[PATH_MAX], path[PATH_MAX];
    CFTypeRef s = name ? s32_cf_from_guest(name) : NULL;
    if (gr8(r + 28) && s && CFGetTypeID(s) == CFStringGetTypeID() && record_path(ae_nth(list, 1, NULL), dir, sizeof(dir))) {
        cf_utf8(s, file, sizeof(file));
        s32_join(path, sizeof(path), dir, file);
        if (access(path, F_OK) == 0) {
            CFURLRef url = CFURLCreateFromFileSystemRepresentation(NULL, (const UInt8 *)path, (CFIndex)strlen(path), false);
            if (url) {
                CFURLSetResourcePropertyForKey(url, kCFURLHasHiddenExtensionKey, kCFBooleanTrue, NULL);
                CFRelease(url);
            }
        }
    }
    R32(c, noErr);
}

static struct nav *put_dialog(struct gcall *c, OSStatus *e)
{
    struct nav *d = nav_of(A(c, 0));
    *e = d ? noErr : paramErr;
    return d && d->kind == K_PUTFILE ? d : NULL;
}

BRIDGE(b_NavDialogGetSaveFileName)
{
    struct nav *d = nav_of(A(c, 0));
    R32(c, d && d->kind == K_PUTFILE && d->save_name ? s32_cf_to_guest(d->save_name) : 0);
}

BRIDGE(b_NavDialogSetSaveFileName)
{
    OSStatus e;
    struct nav *d = put_dialog(c, &e);
    CFStringRef name = d ? guest_string(A(c, 1)) : NULL;
    if (!A(c, 1)) e = paramErr;
    if (name) {
        set_save_name(d, name);
        CFRelease(name);
        if (d->panel && [d->panel isKindOfClass:[NSSavePanel class]]) [(NSSavePanel *)d->panel setNameFieldStringValue:(NSString *)d->save_name];
    }
    R32(c, (uint32_t)e);
}

BRIDGE(b_NavDialogGetSaveFileExtensionHidden)
{
    struct nav *d = nav_of(A(c, 0));
    R32(c, d && d->kind == K_PUTFILE && d->ext_hidden);
}

BRIDGE(b_NavDialogSetSaveFileExtensionHidden)
{
    OSStatus e;
    struct nav *d = put_dialog(c, &e);
    if (d) {
        d->ext_hidden = (uint8_t)A(c, 1) != 0;
        if (d->panel && [d->panel isKindOfClass:[NSSavePanel class]]) [(NSSavePanel *)d->panel setExtensionHidden:d->ext_hidden];
    }
    R32(c, (uint32_t)e);
}

BRIDGE(b_NavDialogSetFilterTypeIdentifiers)
{
    struct nav *d = nav_of(A(c, 0));
    if (!d || (d->kind != K_GETFILE && d->kind != K_CHOOSEFILE)) {
        R32(c, (uint32_t)(d ? noErr : paramErr));
        return;
    }
    release_cf((CFTypeRef *)&d->utis);
    CFTypeRef utis = A(c, 1) ? s32_cf_from_guest(A(c, 1)) : NULL;
    d->has_utis = utis && CFGetTypeID(utis) == CFArrayGetTypeID();
    if (d->has_utis) d->utis = CFArrayCreateCopy(NULL, utis);
    R32(c, noErr);
}

static int before_run_ok(uint32_t selector)
{
    switch (selector) {
    case 1: case 2: case 7: case 8: case 9: case 10: case 17: case 21: case 22: case 23: case 24: case 25: case 28:
        return 1;
    default: return 0;
    }
}

static int32_t set_location(struct nav *d, const char *path)
{
    char canonical[PATH_MAX];
    s32_canonical(path, canonical, sizeof(canonical));
    if (!is_dir(canonical)) s32_parent_path(canonical, d->location, sizeof(d->location));
    else strlcpy(d->location, canonical, sizeof(d->location));
    if (d->panel && [d->panel isKindOfClass:[NSSavePanel class]])
        [(NSSavePanel *)d->panel setDirectoryURL:[NSURL fileURLWithPath:[NSString stringWithUTF8String:d->location]]];
    msg_location(d, M_NEWLOCATION, 0);
    return noErr;
}

static int sort_by_name(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }

static int32_t select_all(struct nav *d)
{
    if (!takes_several(d)) return E_FAILED;
    DIR *dir = opendir(d->location);
    if (!dir) return E_FAILED;
    char **items = NULL;
    int n = 0;
    for (struct dirent *e; (e = readdir(dir));) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        char path[PATH_MAX];
        s32_join(path, sizeof(path), d->location, e->d_name);
        items = realloc(items, sizeof(char *) * (size_t)(n + 1));
        items[n++] = strdup(path);
    }
    closedir(dir);
    if (n) qsort(items, (size_t)n, sizeof(char *), sort_by_name);
    int m = 0;
    for (int k = 0; k < n; ++k) {
        if (enabled(d, items[k], 1)) items[m++] = items[k];
        else free(items[k]);
    }
    set_selection(d, items, m);
    free_paths(items, m);
    msg_paths(d, M_SELECTENTRY, d->sel, d->nsel, 1);
    return noErr;
}

static int32_t custom_control(struct nav *d, uint32_t selector, uint32_t parms)
{
    int file = is_file_kind(d->kind);
    if (d->state == S_CREATED && !before_run_ok(selector)) return selector == 13 ? nsvErr : selector == 20 ? E_UNKNOWN : noErr;
    if (!file && selector != 15 && selector != 16 && selector != 28 && selector != 30) return E_WRONG_CLASS;
    if ((selector >= 23 && selector <= 25) && d->kind != K_PUTFILE) return noErr;
    switch (selector) {
    case 0: {
        char desk[PATH_MAX];
        desktop_location(desk, sizeof(desk));
        strlcpy(d->location, desk, sizeof(d->location));
        msg_location(d, M_SHOWDESKTOP, 1);
        return noErr;
    }
    case 1:
    case 2:
        if (!parms) return paramErr;
        if (selector == 1) d->sort_key = gr16(parms);
        else d->sort_order = gr16(parms);
        return noErr;
    case 3: case 4: case 5: case 6: case 11: case 29: return noErr;
    case 7:
        if (!parms) return paramErr;
        ae_store(parms, fsref_record(d->location));
        return noErr;
    case 8: {
        char path[PATH_MAX];
        if (!parms) return paramErr;
        if (!desc_path(parms, path, sizeof(path))) return E_COERCION;
        return set_location(d, path);
    }
    case 9:
        if (!parms) return paramErr;
        ae_store(parms, path_list(d->sel, d->nsel, 0));
        return noErr;
    case 10: {
        int n = 0;
        char **paths = desc_paths(parms, &n);
        if (d->state == S_RUNNING) {
            free_selection(d);
            msg_paths(d, M_SELECTENTRY, NULL, 0, 1);
        }
        set_selection(d, paths, n);
        free_paths(paths, n);
        if (d->state == S_RUNNING) msg_paths(d, M_SELECTENTRY, d->sel, d->nsel, 1);
        return noErr;
    }
    case 12:
        if (d->nsel == 1 && is_dir(d->sel[0]) && d->kind != K_CHOOSEFOLDER) {
            char path[PATH_MAX];
            strlcpy(path, d->sel[0], sizeof(path));
            free_selection(d);
            return set_location(d, path);
        }
        return control_accept(d);
    case 13: return E_FAILED;
    case 14: {
        uint8_t name[256];
        char host[PATH_MAX], path[PATH_MAX];
        if (!parms) return paramErr;
        s32_pascal_from_guest(parms, name);
        CFStringRef s = CFStringCreateWithPascalString(NULL, name, kCFStringEncodingMacRoman);
        cf_utf8(s, host, sizeof(host));
        if (s) CFRelease(s);
        if (!host[0]) return bdNamErr;
        s32_join(path, sizeof(path), d->location, host);
        return mkdir(path, 0777) == 0 ? noErr : s32_errno_oserr(errno);
    }
    case 15:
        if (file) nav_cancel(d);
        else finish(d, A_CANCEL);
        return noErr;
    case 16: return control_accept(d);
    case 17:
        if (parms) gw8(parms, 0);
        return noErr;
    case 18:
    case 19:
        d->controls = realloc(d->controls, sizeof(uint32_t) * (size_t)(d->ncontrols + 1));
        d->controls[d->ncontrols++] = parms;
        return noErr;
    case 20:
        if (parms) gw16(parms, 1);
        return noErr;
    case 21:
        if (!parms) return paramErr;
        memcpy(d->popup, g2h(parms), SPEC_SIZE);
        msg_popup(d);
        return noErr;
    case 22: {
        if (!parms) return paramErr;
        uint32_t type = gr16(parms);
        memset(d->popup, 0, sizeof(d->popup));
        memcpy(d->popup + 6, &type, 4);
        msg_popup(d);
        return noErr;
    }
    case 23: {
        if (!parms) return paramErr;
        uint8_t out[256] = {0};
        if (d->save_name && !CFStringGetPascalString(d->save_name, out, 256, kCFStringEncodingMacRoman)) {
            CFIndex used = 0;
            CFStringGetBytes(d->save_name, CFRangeMake(0, CFStringGetLength(d->save_name)), kCFStringEncodingMacRoman, '?',
                             false, out + 1, 255, &used);
            out[0] = (uint8_t)used;
        }
        memcpy(g2h(parms), out, (size_t)out[0] + 1);
        return noErr;
    }
    case 24: {
        if (!parms) return paramErr;
        CFStringRef s = pascal_string(parms);
        set_save_name(d, s ? s : CFSTR(""));
        if (s) CFRelease(s);
        return noErr;
    }
    case 25:
        if (!parms) return paramErr;
        memcpy(d->edit_sel, g2h(parms), 4);
        return noErr;
    case 26: return select_all(d);
    case 27: {
        if (!strcmp(d->location, "/")) return E_FAILED;
        char parent[PATH_MAX];
        s32_parent_path(d->location, parent, sizeof(parent));
        return set_location(d, parent);
    }
    case 28:
        if (!parms) return paramErr;
        d->action_state = gr32(parms);
        return noErr;
    case 30: finish(d, -1); return noErr;
    }
    return E_UNKNOWN;
}

BRIDGE(b_NavCustomControl)
{
    struct nav *d = nav_of(A(c, 0));
    uint32_t selector = A(c, 1);
    if (!d) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    if (selector > 30) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    if (d->state == S_ENDED) {
        R32(c, (uint32_t)E_WRONG_STATE);
        return;
    }
    S32NavDialog *obj = [d->obj retain];
    int32_t e = custom_control(d, selector, A(c, 2));
    [obj release];
    R32(c, (uint32_t)e);
}

BRIDGE(b_NavGetDefaultDialogCreationOptions)
{
    uint32_t o = A(c, 0);
    if (!o) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    memset(g2h(o), 0, O_SIZE);
    gw32(o + 2, F_DEFAULTS);
    gw16(o + 6, (uint16_t)-1);
    gw16(o + 8, (uint16_t)-1);
    gw32(o + 42, MOD_APP);
    R32(c, noErr);
}

BRIDGE(b_NavGetDefaultDialogOptions)
{
    uint32_t o = A(c, 0);
    if (!o) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    memset(g2h(o), 0, 2048);
    gw32(o + 2, F_DEFAULTS);
    gw16(o + 6, (uint16_t)-1);
    gw16(o + 8, (uint16_t)-1);
    R32(c, noErr);
}

static OSStatus classic_options(struct nav *d, uint32_t o)
{
    if (!o) return noErr;
    if (gr16(o) != 0) return paramErr;
    d->flags = gr32(o + 2);
    d->location_v = (int16_t)gr16(o + 6);
    d->location_h = (int16_t)gr16(o + 8);
    d->client_name = pascal_string(o + 10);
    d->title = pascal_string(o + 266);
    d->action_label = pascal_string(o + 522);
    d->cancel_label = pascal_string(o + 778);
    CFStringRef name = pascal_string(o + 1034);
    set_save_name(d, name);
    if (name) CFRelease(name);
    d->message = pascal_string(o + 1290);
    d->pref_key = gr32(o + 1546);
    uint32_t h = gr32(o + 1550), p = h ? gr32(h) : 0;
    if (p) {
        CFMutableArrayRef names = CFArrayCreateMutable(NULL, 0, &kCFTypeArrayCallBacks);
        for (uint32_t k = 0; k < s32_handle_size(h) / SPEC_SIZE; ++k) {
            CFStringRef s = pascal_string(p + k * SPEC_SIZE + 10);
            CFArrayAppendValue(names, s ? s : CFSTR(""));
            if (s) CFRelease(s);
        }
        d->popup_ext = names;
    }
    return noErr;
}

static void classic_location(struct nav *d, uint32_t desc)
{
    if (!desc) return;
    char path[PATH_MAX];
    if (desc_path(desc, path, sizeof(path)) && is_dir(path)) s32_canonical(path, d->location, sizeof(d->location));
    else desktop_location(d->location, sizeof(d->location));
}

static OSStatus classic(int kind, uint32_t location, uint32_t reply, uint32_t options, uint32_t event_proc,
                        uint32_t filter, uint32_t types, uint32_t ud, struct nav **out)
{
    *out = NULL;
    if (!reply) return paramErr;
    struct nav *d = new_dialog(kind);
    d->classic = 1;
    OSStatus e = classic_options(d, options);
    if (e == noErr && kind == K_PUTFILE && (d->flags & F_DONTRESOLVE)) e = paramErr;
    if (e) {
        [d->obj release];
        return e;
    }
    d->event_proc = event_proc;
    d->filter_proc = filter;
    d->client_data = ud;
    take_types(d, types);
    classic_location(d, location);
    *out = d;
    return noErr;
}

static OSStatus classic_finish(struct nav *d, uint32_t reply)
{
    finish_setup(d);
    run_dialog(d);
    fill_reply(d, reply, 1);
    OSStatus e = gr8(reply + 2) ? noErr : userCanceledErr;
    [d->obj release];
    return e;
}

static void classic_file(struct gcall *c, int kind, uint32_t location, uint32_t reply, uint32_t options, uint32_t event_proc,
                         uint32_t filter, uint32_t types, uint32_t ud)
{
    struct nav *d;
    OSStatus e = classic(kind, location, reply, options, event_proc, filter, types, ud, &d);
    R32(c, (uint32_t)(e ? e : classic_finish(d, reply)));
}

BRIDGE(b_NavGetFile) { classic_file(c, K_GETFILE, A(c, 0), A(c, 1), A(c, 2), A(c, 3), A(c, 5), A(c, 6), A(c, 7)); }
BRIDGE(b_NavChooseFile) { classic_file(c, K_CHOOSEFILE, A(c, 0), A(c, 1), A(c, 2), A(c, 3), A(c, 5), A(c, 6), A(c, 7)); }
BRIDGE(b_NavChooseFolder) { classic_file(c, K_CHOOSEFOLDER, A(c, 0), A(c, 1), A(c, 2), A(c, 3), A(c, 4), 0, A(c, 5)); }
BRIDGE(b_NavChooseVolume) { classic_file(c, K_CHOOSEVOLUME, A(c, 0), A(c, 1), A(c, 2), A(c, 3), A(c, 4), 0, A(c, 5)); }
BRIDGE(b_NavChooseObject) { classic_file(c, K_CHOOSEOBJECT, A(c, 0), A(c, 1), A(c, 2), A(c, 3), A(c, 4), 0, A(c, 5)); }
BRIDGE(b_NavNewFolder) { classic_file(c, K_NEWFOLDER, A(c, 0), A(c, 1), A(c, 2), A(c, 3), 0, 0, A(c, 4)); }

BRIDGE(b_NavPutFile)
{
    struct nav *d;
    OSStatus e = classic(K_PUTFILE, A(c, 0), A(c, 1), A(c, 2), A(c, 3), 0, 0, A(c, 6), &d);
    if (!e) {
        d->file_type = A(c, 4);
        d->file_creator = A(c, 5);
        e = classic_finish(d, A(c, 1));
    }
    R32(c, (uint32_t)e);
}

static void classic_ask(struct gcall *c, int kind, uint32_t options, uint32_t action, uint32_t reply, uint32_t event_proc,
                        uint32_t ud, int custom)
{
    if (!reply) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    struct nav *d = new_dialog(kind);
    d->classic = 1;
    OSStatus e = classic_options(d, options);
    if (e) {
        [d->obj release];
        R32(c, (uint32_t)e);
        return;
    }
    if (!custom) release_cf((CFTypeRef *)&d->message);
    d->ask_action = action;
    d->event_proc = event_proc;
    d->client_data = ud;
    run_dialog(d);
    uint32_t result;
    if (kind == K_ASKSAVE) result = d->action == A_SAVECHANGES ? 1 : d->action == A_DONTSAVE ? 3 : 2;
    else result = d->action == A_DISCARD ? 1 : 2;
    gw32(reply, result);
    [d->obj release];
    R32(c, noErr);
}

BRIDGE(b_NavAskSaveChanges) { classic_ask(c, K_ASKSAVE, A(c, 0), A(c, 1), A(c, 2), A(c, 3), A(c, 4), 0); }
BRIDGE(b_NavCustomAskSaveChanges) { classic_ask(c, K_ASKSAVE, A(c, 0), 0, A(c, 1), A(c, 2), A(c, 3), 1); }
BRIDGE(b_NavAskDiscardChanges) { classic_ask(c, K_ASKDISCARD, A(c, 0), 0, A(c, 1), A(c, 2), A(c, 3), 0); }

BRIDGE(b_NavNoErr) { R32(c, noErr); }
BRIDGE(b_NavServicesCanRun) { R32(c, 1); }
BRIDGE(b_NavLibraryVersion) { R32(c, 0x03108000); }

static const struct bridge_def defs[] = {
    BFN("_NewNavEventUPP", bridge_upp_new),
    BFN("_NewNavPreviewUPP", bridge_upp_new),
    BFN("_NewNavObjectFilterUPP", bridge_upp_new),
    BFN("_DisposeNavEventUPP", bridge_upp_dispose),
    BFN("_DisposeNavPreviewUPP", bridge_upp_dispose),
    BFN("_DisposeNavObjectFilterUPP", bridge_upp_dispose),
    BFN("_InvokeNavEventUPP", bridge_upp_invoke3),
    BFN("_InvokeNavPreviewUPP", bridge_upp_invoke2),
    BFN("_InvokeNavObjectFilterUPP", bridge_upp_invoke4),
    BFN("_NavLibraryVersion", b_NavLibraryVersion),
    BFN("_NavServicesCanRun", b_NavServicesCanRun),
    BFN("_NavLoad", b_NavNoErr),
    BFN("_NavUnload", b_NavNoErr),
    BFN("_NavCreatePreview", b_NavNoErr),
    BFN("_NavTranslateFile", b_NavNoErr),
    BFN("_NavGetDefaultDialogCreationOptions", b_NavGetDefaultDialogCreationOptions),
    BFN("_NavGetDefaultDialogOptions", b_NavGetDefaultDialogOptions),
    BFN("_NavCreateGetFileDialog", b_NavCreateGetFileDialog),
    BFN("_NavCreatePutFileDialog", b_NavCreatePutFileDialog),
    BFN("_NavCreateAskReviewDocumentsDialog", b_NavCreateAskReviewDocumentsDialog),
    BFN("_NavCreateAskSaveChangesDialog", b_NavCreateAskSaveChangesDialog),
    BFN("_NavCreateAskDiscardChangesDialog", b_NavCreateAskDiscardChangesDialog),
    BFN("_NavCreateChooseFileDialog", b_NavCreateChooseFileDialog),
    BFN("_NavCreateChooseFolderDialog", b_NavCreateChooseFolderDialog),
    BFN("_NavCreateChooseVolumeDialog", b_NavCreateChooseVolumeDialog),
    BFN("_NavCreateChooseObjectDialog", b_NavCreateChooseObjectDialog),
    BFN("_NavCreateNewFolderDialog", b_NavCreateNewFolderDialog),
    BFN("_NavDialogRun", b_NavDialogRun),
    BFN("_NavDialogDispose", b_NavDialogDispose),
    BFN("_NavDialogGetWindow", b_NavDialogGetWindow),
    BFN("_NavDialogGetUserAction", b_NavDialogGetUserAction),
    BFN("_NavDialogGetReply", b_NavDialogGetReply),
    BFN("_NavDialogGetSaveFileName", b_NavDialogGetSaveFileName),
    BFN("_NavDialogSetSaveFileName", b_NavDialogSetSaveFileName),
    BFN("_NavDialogGetSaveFileExtensionHidden", b_NavDialogGetSaveFileExtensionHidden),
    BFN("_NavDialogSetSaveFileExtensionHidden", b_NavDialogSetSaveFileExtensionHidden),
    BFN("_NavDialogSetFilterTypeIdentifiers", b_NavDialogSetFilterTypeIdentifiers),
    BFN("_NavCustomControl", b_NavCustomControl),
    BFN("_NavDisposeReply", b_NavDisposeReply),
    BFN("_NavCompleteSave", b_NavCompleteSave),
    BFN("_NavGetFile", b_NavGetFile),
    BFN("_NavPutFile", b_NavPutFile),
    BFN("_NavAskSaveChanges", b_NavAskSaveChanges),
    BFN("_NavCustomAskSaveChanges", b_NavCustomAskSaveChanges),
    BFN("_NavAskDiscardChanges", b_NavAskDiscardChanges),
    BFN("_NavChooseFile", b_NavChooseFile),
    BFN("_NavChooseFolder", b_NavChooseFolder),
    BFN("_NavChooseVolume", b_NavChooseVolume),
    BFN("_NavChooseObject", b_NavChooseObject),
    BFN("_NavNewFolder", b_NavNewFolder),
};

void bridge_nav_services_register(void) { bridge_register(defs, sizeof(defs) / sizeof(defs[0])); }
