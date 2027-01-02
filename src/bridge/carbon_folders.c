#include "bridge.h"
#include "carbon_files.h"

#include <CoreFoundation/CoreFoundation.h>
#include <errno.h>
#include <limits.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

enum {
    fnfErr = -43,
    paramErr = -50,
    dirNFErr = -120,
    afpAccessDenied = -5000,
    nsvErr = -35,
    badFolderDescErr = -4270,
    duplicateFolderDescErr = -4271,
    invalidFolderTypeErr = -4273,
    duplicateRoutingErr = -4274,
    routingNotFoundErr = -4275,
    badRoutingSizeErr = -4276,
    kOnSystemDisk = -32768,
    kOnAppropriateDisk = -32767,
    kSystemDomain = -32766,
    kLocalDomain = -32765,
    kNetworkDomain = -32764,
    kUserDomain = -32763,
    DESC_SIZE = 96,
    ROUTING_SIZE = 20,
};

static const uint32_t kRelativeFolder = 'relf', kRedirectedRelativeFolder = 'rrel', kSpecialFolder = 'spcf';

struct folder_desc {
    uint32_t type, flags, cls, location, badge_signature, badge_type;
    uint8_t name[64];
};

struct routing {
    uint32_t file_type, from, to, flags;
};

struct notification {
    uint32_t proc, refcon;
};

static pthread_mutex_t folders_lock = PTHREAD_RECURSIVE_MUTEX_INITIALIZER;
static struct folder_desc *added;
static size_t added_count;
static struct routing *routings;
static size_t routing_count;
static struct notification *notifications;
static size_t notification_count;
static _Thread_local int lookup_depth;

enum placement { FIXED, HOME, USER_FIRST, LOCAL_FIRST, SYSTEM_FIRST };

struct folder_type {
    uint32_t type;
    enum placement placement;
    const char *path;
    const char *name;
};

static const struct folder_type folder_types[] = {
    {'acmp', LOCAL_FIRST, "Audio/Plug-Ins/Components", NULL},
    {'adig', USER_FIRST, "Audio/Plug-Ins/Digidesign", NULL},
    {'adio', LOCAL_FIRST, "Audio", NULL},
    {0x616578c4, HOME, "Applications/Extras", NULL},
    {'alrt', LOCAL_FIRST, "Audio/Sounds/Alerts", NULL},
    {'aplg', LOCAL_FIRST, "Audio/Plug-Ins", NULL},
    {'appr', SYSTEM_FIRST, "Appearance", NULL},
    {'apps', HOME, "Applications", NULL},
    {'apst', SYSTEM_FIRST, "Audio/Presets", NULL},
    {'asav', USER_FIRST, "Autosave Information", NULL},
    {'asnd', LOCAL_FIRST, "Audio/Sounds", NULL},
    {'astl', USER_FIRST, "Assistants", NULL},
    {0x617374c4, HOME, "Assistants", NULL},
    {'asup', LOCAL_FIRST, "Application Support", NULL},
    {'auth', SYSTEM_FIRST, "Filesystems/AppleShare/Authentication", NULL},
    {'avst', USER_FIRST, "Audio/Plug-Ins/VST", NULL},
    {'bank', LOCAL_FIRST, "Audio/Sounds/Banks", NULL},
    {'brdg', SYSTEM_FIRST, "CFMSupport/BridgeLibraries", NULL},
    {'cach', LOCAL_FIRST, "Caches", NULL},
    {'carb', SYSTEM_FIRST, "Carbon", NULL},
    {'ccmm', SYSTEM_FIRST, "ColorSync/CMMs", NULL},
    {'cmnu', LOCAL_FIRST, "Contextual Menu Items", NULL},
    {'cmpd', SYSTEM_FIRST, "Components", NULL},
    {'cmps', USER_FIRST, "Compositions", NULL},
    {'cpkr', USER_FIRST, "ColorPickers", NULL},
    {'cprf', USER_FIRST, "Classic", NULL},
    {'cscr', SYSTEM_FIRST, "ColorSync/Scripting", NULL},
    {'csrv', SYSTEM_FIRST, "CoreServices", NULL},
    {'cusr', HOME, "", NULL},
    {'dapp', HOME, "Developer/Applications", NULL},
    {'ddoc', HOME, "Developer/ADC Reference Library", NULL},
    {'desk', HOME, "Desktop", NULL},
    {'devf', HOME, "Developer", NULL},
    {'devh', HOME, "Developer/ADC Reference Library/Help", NULL},
    {'dict', USER_FIRST, "Dictionaries", NULL},
    {'dlib', HOME, "Library", NULL},
    {'dock', USER_FIRST, "Carbon/Dock Folder", NULL},
    {'docs', HOME, "Documents", NULL},
    {'down', HOME, "Downloads", NULL},
    {'dplg', LOCAL_FIRST, "DirectoryServices/PlugIns", NULL},
    {'drop', HOME, "Public/Drop Box", NULL},
    {'dsrv', LOCAL_FIRST, "DirectoryServices", NULL},
    {'dtop', HOME, "", NULL},
    {0x647470c4, LOCAL_FIRST, "Desktop Pictures", NULL},
    {'empt', HOME, ".Trash", "Network Trash Folder"},
    {'empz', LOCAL_FIRST, "StartupItems", NULL},
    {'fasf', USER_FIRST, "Scripts/Folder Action Scripts", NULL},
    {'favs', USER_FIRST, "Favorites", NULL},
    {'fbcf', HOME, "TheFindByContentFolder", NULL},
    {'fbcx', USER_FIRST, "Indexes/FindByContent", NULL},
    {'flnt', SYSTEM_FIRST, "Caches/Cleanup At Startup", NULL},
    {'flow', USER_FIRST, "Workflows", NULL},
    {'fncl', USER_FIRST, "FontCollections", NULL},
    {'fnds', SYSTEM_FIRST, "Find", NULL},
    {'font', SYSTEM_FIRST, "Fonts", NULL},
    {'fram', SYSTEM_FIRST, "Frameworks", NULL},
    {'fsys', SYSTEM_FIRST, "Filesystems", NULL},
    {'fvoc', SYSTEM_FIRST, "Speech/Voices", NULL},
    {'ilgf', LOCAL_FIRST, "Receipts", NULL},
    {'imov', USER_FIRST, "iMovie", NULL},
    {'impi', USER_FIRST, "iMovie/Plug-ins", NULL},
    {'impr', SYSTEM_FIRST, "Printers", NULL},
    {'imse', USER_FIRST, "iMovie/Sound Effects", NULL},
    {'indx', SYSTEM_FIRST, "Indexes", NULL},
    {'info', LOCAL_FIRST, "Documentation", NULL},
    {'inpf', USER_FIRST, "Input Methods", NULL},
    {'inpt', USER_FIRST, "InputManagers", NULL},
    {'issd', USER_FIRST, "Internet Search Sites/.Downloads", NULL},
    {'issf', USER_FIRST, "Internet Search Sites", NULL},
    {'kchn', USER_FIRST, "Keychains", NULL},
    {'kext', SYSTEM_FIRST, "Extensions", NULL},
    {'klay', SYSTEM_FIRST, "Keyboard Layouts", NULL},
    {'logs', USER_FIRST, "Logs", NULL},
    {'macs', FIXED, "/System", NULL},
    {'mang', USER_FIRST, "Managed Items", NULL},
    {'mcxr', FIXED, "/", "/"},
    {'mdoc', HOME, "Movies", NULL},
    {'midi', LOCAL_FIRST, "Audio/MIDI Drivers", NULL},
    {'odst', SYSTEM_FIRST, "Stationery", NULL},
    {'pdoc', HOME, "Pictures", NULL},
    {'pfrm', SYSTEM_FIRST, "PrivateFrameworks", NULL},
    {'ppan', SYSTEM_FIRST, "PreferencePanes", NULL},
    {'ppdf', SYSTEM_FIRST, "Printers/PPDs", NULL},
    {'pref', USER_FIRST, "Preferences", NULL},
    {'prnt', SYSTEM_FIRST, "Printers/PrintMonitor Documents", NULL},
    {'prof', SYSTEM_FIRST, "ColorSync/Profiles", NULL},
    {'pubb', HOME, "Public", NULL},
    {'qlck', USER_FIRST, "QuickLook", NULL},
    {'qtex', SYSTEM_FIRST, "QuickTime", NULL},
    {'rapp', USER_FIRST, "Recent Applications", NULL},
    {'rcpt', LOCAL_FIRST, "Receipts", NULL},
    {'rdoc', USER_FIRST, "Recent Documents", NULL},
    {'root', HOME, "", NULL},
    {'rotf', HOME, "", NULL},
    {'rsvr', USER_FIRST, "Recent Servers", NULL},
    {'scch', USER_FIRST, "Caches/Metadata", NULL},
    {'scrn', USER_FIRST, "Screen Savers", NULL},
    {0x736372c4, USER_FIRST, "Scripts", NULL},
    {'sdat', FIXED, "/Users/Shared", "/Users/Shared"},
    {'shar', SYSTEM_FIRST, "Filesystems/AppleShare", NULL},
    {'simp', USER_FIRST, "Spotlight", NULL},
    {'site', HOME, "Sites", NULL},
    {'snds', SYSTEM_FIRST, "Appearance/Sound Sets", NULL},
    {'spch', SYSTEM_FIRST, "Speech", NULL},
    {'spki', SYSTEM_FIRST, "Speech/Speakable Items", NULL},
    {'spot', USER_FIRST, "Saved Searches", NULL},
    {'sprf', SYSTEM_FIRST, "PreferencePanes", NULL},
    {'ssnd', SYSTEM_FIRST, "Sounds", NULL},
    {'svcs', USER_FIRST, "Services", NULL},
    {'sync', SYSTEM_FIRST, "ColorSync", NULL},
    {'temp', FIXED, "", "TemporaryItems"},
    {'thme', SYSTEM_FIRST, "Appearance/Theme Files", NULL},
    {'trsh', HOME, ".Trash", NULL},
    {'usrs', FIXED, "/Users", "/Users"},
    {'utmp', FIXED, "", NULL},
    {0x757469c4, HOME, "Applications/Utilities", NULL},
    {'vtmp', USER_FIRST, "Caches/TemporaryItems", NULL},
    {'wcmp', SYSTEM_FIRST, "QuickTime", NULL},
    {'wdgt', USER_FIRST, "Widgets", NULL},
    {'xapp', FIXED, "/Applications", "/Applications"},
    {'xdev', FIXED, "/Developer", "/Developer"},
    {'xdoc', FIXED, "/Library/Documentation", NULL},
    {'xlib', FIXED, "/Library", "/Library"},
    {'xmac', FIXED, "/MacOSX", "/MacOSX"},
    {0xb5646f63, HOME, "Music", NULL},
    {0xc4686c70, LOCAL_FIRST, "Documentation/Help", NULL},
    {0xc46c6962, SYSTEM_FIRST, "CFMSupport", NULL},
    {0xc46d6f64, SYSTEM_FIRST, "Modem Scripts", NULL},
    {0xc46e6574, SYSTEM_FIRST, "Internet Plug-Ins", NULL},
    {0xc4736372, SYSTEM_FIRST, "ScriptingAdditions", NULL},
    {0xc4746578, SYSTEM_FIRST, "Text Encodings", NULL},
};
static const size_t folder_type_count = sizeof(folder_types) / sizeof(folder_types[0]);

static const struct folder_type *builtin_folder(uint32_t type)
{
    for (size_t k = 0; k < folder_type_count; ++k) {
        if (folder_types[k].type == type) return &folder_types[k];
    }
    return NULL;
}

static const char *home(void)
{
    const char *h = s32_home();
    return h && h[0] ? h : "/tmp";
}

static const char *temporary(void)
{
    const char *t = getenv("TMPDIR");
    return t && t[0] ? t : "/tmp";
}

static int make_folders(const char *path)
{
    char buffer[PATH_MAX];
    strlcpy(buffer, path, sizeof(buffer));
    for (char *p = buffer + 1; *p; ++p) {
        if (*p != '/') continue;
        *p = '\0';
        mkdir(buffer, 0755);
        *p = '/';
    }
    if (mkdir(buffer, 0755) == 0 || errno == EEXIST) return noErr;
    return errno == EACCES || errno == EPERM || errno == EROFS ? afpAccessDenied : fnfErr;
}

static int any_domain(int16_t domain) { return domain == 0 || domain == kOnSystemDisk || domain == kOnAppropriateDisk; }

/* Without a domain, folders that need an administrator's rights today are looked up in the user's
   Library, so that a program can still write its files there. */
static int personal(uint32_t type) { return type == 'asup' || type == 'pref' || type == 'dlib'; }

static int builtin_path(int16_t domain, const struct folder_type *f, char *out, size_t size)
{
    int volume = s32_volume_ok(domain) && !any_domain(domain);
    if (f->type == 'asup' && (volume || any_domain(domain))) s32_library_any_domain();
    const char *root = volume ? s32_volume_path(domain) : NULL;
    if (domain == kUserDomain || ((volume || any_domain(domain)) && personal(f->type))) domain = kUserDomain;
    else if (volume) domain = kLocalDomain;
    else if (domain == kNetworkDomain && f->type != 'cusr' && (f->placement != FIXED || f->type == 'temp')) return 0;
    else if (!any_domain(domain) && (domain < kSystemDomain || domain > kUserDomain)) return 0;
    int any = any_domain(domain), user = domain == kUserDomain;
    switch (f->type) {
    case 'temp':
        if (user) snprintf(out, size, "%s/Library/Caches/TemporaryItems", home());
        else s32_join(out, size, temporary(), "TemporaryItems");
        return 1;
    case 'utmp':
        if (user) snprintf(out, size, "%s/Library/Caches", home());
        else snprintf(out, size, "%s", temporary());
        return 1;
    case 'flnt':
        if (user) snprintf(out, size, "%s/Library/%s", home(), f->path);
        else s32_join(out, size, temporary(), "Cleanup At Startup");
        return 1;
    case 'cusr': snprintf(out, size, "%s", home()); return 1;
    case 'root':
    case 'rotf':
    case 'dtop':
        snprintf(out, size, "%s", user ? home() : root ? root : domain == kLocalDomain ? "/Library" : "/System");
        return 1;
    case 'dlib':
        snprintf(out, size, "%s%s", user ? home() : domain == kSystemDomain ? "/System" : "", "/Library");
        return 1;
    case 'apps':
    case 0x757469c4: snprintf(out, size, "%s/%s", user ? home() : "", f->path); return 1;
    case 'trsh':
    case 'empt':
        if (volume) user = 1;
        break;
    }
    switch (f->placement) {
    case FIXED: snprintf(out, size, "%s", f->path); return 1;
    case HOME:
        snprintf(out, size, "%s/%s", home(), f->path);
        return user || any;
    case USER_FIRST: user |= any; break;
    case LOCAL_FIRST: break;
    case SYSTEM_FIRST:
        if (any) domain = kSystemDomain;
        break;
    }
    if (user) snprintf(out, size, "%s/Library/%s", home(), f->path);
    else snprintf(out, size, "%s/Library/%s", domain == kSystemDomain ? "/System" : "", f->path);
    return 1;
}

static int standard_home_folder(uint32_t type, const char *path)
{
    static const uint32_t standard[] = {'pref', 'asup', 'cach', 'docs', 'desk', 'mdoc', 0xb5646f63,
                                        'pdoc', 'down', 'site', 'pubb', 'dlib', 'font', 'logs'};
    size_t n = strlen(home());
    if (strncmp(path, home(), n) != 0 || path[n] != '/') return 0;
    for (size_t k = 0; k < sizeof(standard) / sizeof(standard[0]); ++k) {
        if (standard[k] == type) return 1;
    }
    return 0;
}

static struct folder_desc *find_added(uint32_t type)
{
    for (size_t k = 0; k < added_count; ++k) {
        if (added[k].type == type) return &added[k];
    }
    return NULL;
}

static void user_folder(const struct folder_type *f, char *out, size_t size)
{
    char path[PATH_MAX];
    builtin_path(kUserDomain, f, path, sizeof(path));
    s32_canonical(path, out, size);
}

static int describe(uint32_t type, struct folder_desc *d)
{
    pthread_mutex_lock(&folders_lock);
    struct folder_desc *found = find_added(type);
    if (found) *d = *found;
    pthread_mutex_unlock(&folders_lock);
    if (found) return 1;
    const struct folder_type *f = builtin_folder(type);
    if (!f) return 0;
    char path[PATH_MAX], parent[PATH_MAX];
    user_folder(f, path, sizeof(path));
    s32_parent_path(path, parent, sizeof(parent));
    memset(d, 0, sizeof(*d));
    d->type = type;
    d->cls = kSpecialFolder;
    for (size_t k = 0; k < folder_type_count; ++k) {
        char other[PATH_MAX];
        if (&folder_types[k] == f) continue;
        user_folder(&folder_types[k], other, sizeof(other));
        if (!strcmp(other, parent)) {
            d->cls = kRelativeFolder;
            d->location = folder_types[k].type;
            break;
        }
    }
    uint8_t name[S32_MAC_NAME_MAX + 1];
    s32_mac_name(f->name ? f->name : path, name);
    if (f->name && f->name[0] == '/') {
        name[0] = (uint8_t)strlen(f->name);
        memcpy(name + 1, f->name, name[0]);
    }
    memcpy(d->name, name, (size_t)name[0] + 1);
    return 1;
}

static int added_folder_path(int16_t domain, uint32_t type, int create, char *out, size_t size)
{
    pthread_mutex_lock(&folders_lock);
    struct folder_desc *found = find_added(type), d;
    if (found) d = *found;
    pthread_mutex_unlock(&folders_lock);
    if (!found) return fnfErr;
    if (d.cls != kRelativeFolder && d.cls != kRedirectedRelativeFolder) return badFolderDescErr;
    if (lookup_depth > 8) return fnfErr;
    char parent[PATH_MAX];
    ++lookup_depth;
    int err = s32_folder_path(domain, d.location, create, parent, sizeof(parent));
    --lookup_depth;
    if (err) return err;
    char component[PATH_MAX] = "";
    CFStringRef name = CFStringCreateWithBytes(NULL, d.name + 1, d.name[0], kCFStringEncodingMacRoman, false);
    if (name) CFStringGetFileSystemRepresentation(name, component, sizeof(component));
    if (name) CFRelease(name);
    for (char *p = component; *p; ++p) {
        if (*p == '/') *p = ':';
    }
    if (!component[0]) return fnfErr;
    s32_join(out, size, parent, component);
    struct stat st;
    if (stat(out, &st) == 0) return S_ISDIR(st.st_mode) ? noErr : fnfErr;
    return create ? make_folders(out) : fnfErr;
}

int s32_folder_path(int16_t domain, uint32_t type, int create, char *out, size_t size)
{
    const struct folder_type *f = builtin_folder(type);
    struct stat st;
    if (!f) return added_folder_path(domain, type, create, out, size);
    if (domain > kUserDomain && !s32_volume_ok(domain)) return nsvErr;
    if (!builtin_path(domain, f, out, size)) return fnfErr;
    if (stat(out, &st) == 0) return noErr;
    if (create || standard_home_folder(type, out) || (type == 'temp' && domain != kUserDomain)) return make_folders(out);
    return fnfErr;
}

int s32_folder_lookup(int16_t domain, uint32_t type, char *out, size_t size)
{
    const struct folder_type *f = builtin_folder(type);
    struct stat st;
    if (!f) return added_folder_path(domain, type, 0, out, size) == noErr;
    return builtin_path(domain, f, out, size) && stat(out, &st) == 0;
}

static void store_desc(uint32_t out, uint32_t size, const struct folder_desc *d)
{
    uint8_t record[DESC_SIZE];
    uint32_t fields[8] = {DESC_SIZE, d->type, d->flags, d->cls, d->location, d->badge_signature, d->badge_type, 0};
    memcpy(record, fields, sizeof(fields));
    memset(record + 32, 0, 64);
    memcpy(record + 32, d->name, (size_t)d->name[0] + 1);
    memcpy(g2h(out), record, size < DESC_SIZE ? size : DESC_SIZE);
}

BRIDGE(b_GetFolderDescriptor)
{
    int32_t size = (int32_t)A(c, 1);
    struct folder_desc d;
    if (size < 4 || !A(c, 2)) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    if (!describe(A(c, 0), &d)) {
        R32(c, (uint32_t)invalidFolderTypeErr);
        return;
    }
    store_desc(A(c, 2), (uint32_t)size, &d);
    R32(c, noErr);
}

static int unnamed(uint32_t type) { return type == 'root' || type == 'rotf' || type == 'dtop' || type == 'utmp'; }

BRIDGE(b_GetFolderName)
{
    struct folder_desc d;
    if (unnamed(A(c, 1)) || !describe(A(c, 1), &d)) {
        R32(c, (uint32_t)invalidFolderTypeErr);
        return;
    }
    if (A(c, 2)) gw16(A(c, 2), (uint16_t)A(c, 0));
    if (A(c, 3)) memcpy(g2h(A(c, 3)), d.name, (size_t)d.name[0] + 1);
    R32(c, noErr);
}

BRIDGE(b_GetFolderNameUnicode)
{
    struct folder_desc d;
    if (unnamed(A(c, 1)) || !describe(A(c, 1), &d)) {
        R32(c, (uint32_t)invalidFolderTypeErr);
        return;
    }
    if (A(c, 2)) gw16(A(c, 2), (uint16_t)A(c, 0));
    if (A(c, 3)) {
        CFStringRef name = CFStringCreateWithBytes(NULL, d.name + 1, d.name[0], kCFStringEncodingMacRoman, false);
        CFIndex length = name ? CFStringGetLength(name) : 0;
        if (length > 255) length = 255;
        UniChar units[255];
        if (name) CFStringGetCharacters(name, CFRangeMake(0, length), units);
        if (name) CFRelease(name);
        gw16(A(c, 3), (uint16_t)length);
        for (CFIndex k = 0; k < length; ++k) gw16(A(c, 3) + 2 + 2 * (uint32_t)k, units[k]);
    }
    R32(c, noErr);
}

BRIDGE(b_AddFolderDescriptor)
{
    uint32_t type = A(c, 0), name = A(c, 6);
    int replace = (uint8_t)A(c, 7) != 0;
    pthread_mutex_lock(&folders_lock);
    struct folder_desc *d = find_added(type);
    int16_t err = noErr;
    if ((d || builtin_folder(type)) && !replace) {
        err = duplicateFolderDescErr;
    } else {
        if (!d) {
            added = realloc(added, (added_count + 1) * sizeof(*added));
            d = &added[added_count++];
        }
        memset(d, 0, sizeof(*d));
        d->type = type;
        d->flags = A(c, 1);
        d->cls = A(c, 2);
        d->location = A(c, 3);
        d->badge_signature = A(c, 4);
        d->badge_type = A(c, 5);
        if (name) {
            uint8_t length = gr8(name) > 63 ? 63 : gr8(name);
            d->name[0] = length;
            memcpy(d->name + 1, g2h(name + 1), length);
        }
    }
    pthread_mutex_unlock(&folders_lock);
    R32(c, (uint32_t)(int32_t)err);
}

BRIDGE(b_RemoveFolderDescriptor)
{
    uint32_t type = A(c, 0);
    pthread_mutex_lock(&folders_lock);
    struct folder_desc *d = find_added(type);
    if (d) {
        size_t k = (size_t)(d - added);
        memmove(&added[k], &added[k + 1], (added_count - k - 1) * sizeof(*added));
        --added_count;
    }
    pthread_mutex_unlock(&folders_lock);
    R32(c, noErr);
}

static size_t folder_type_list(uint32_t **out)
{
    size_t n = 0;
    pthread_mutex_lock(&folders_lock);
    uint32_t *list = malloc((folder_type_count + added_count) * sizeof(uint32_t));
    for (size_t k = 0; k < folder_type_count; ++k) list[n++] = folder_types[k].type;
    for (size_t k = 0; k < added_count; ++k) {
        if (!builtin_folder(added[k].type)) list[n++] = added[k].type;
    }
    pthread_mutex_unlock(&folders_lock);
    *out = list;
    return n;
}

BRIDGE(b_GetFolderTypes)
{
    uint32_t *list;
    size_t count = folder_type_list(&list);
    if (A(c, 1)) gw32(A(c, 1), (uint32_t)count);
    if (A(c, 2)) {
        for (size_t k = 0; k < count && k < A(c, 0); ++k) gw32(A(c, 2) + 4 * (uint32_t)k, list[k]);
    }
    free(list);
    R32(c, noErr);
}

BRIDGE(b_IdentifyFolder)
{
    uint32_t *list;
    size_t count = folder_type_list(&list);
    uint32_t dir = A(c, 1), found = 0;
    for (size_t k = 0; k < count && !found; ++k) {
        char path[PATH_MAX], clean[PATH_MAX];
        if (!s32_folder_lookup(kUserDomain, list[k], path, sizeof(path))) continue;
        s32_canonical(path, clean, sizeof(clean));
        if (s32_node_id(clean) == dir) found = list[k];
    }
    free(list);
    if (found && A(c, 2)) gw32(A(c, 2), found);
    R32(c, found ? noErr : (uint32_t)invalidFolderTypeErr);
}

BRIDGE(b_FindFolderExtended)
{
    char path[PATH_MAX], clean[PATH_MAX];
    int err = s32_folder_path((int16_t)A(c, 0), A(c, 1), (uint8_t)A(c, 2) != 0, path, sizeof(path));
    if (!err) {
        s32_canonical(path, clean, sizeof(clean));
        if (A(c, 5)) gw16(A(c, 5), (uint16_t)s32_volume_of(clean));
        if (A(c, 6)) gw32(A(c, 6), s32_dir_id(clean));
    }
    R32(c, (uint32_t)err);
}

BRIDGE(b_FSFindFolderExtended)
{
    char path[PATH_MAX], clean[PATH_MAX];
    int err = s32_folder_path((int16_t)A(c, 0), A(c, 1), (uint8_t)A(c, 2) != 0, path, sizeof(path));
    if (!err) {
        s32_canonical(path, clean, sizeof(clean));
        s32_fsref_store(A(c, 5), clean);
    }
    R32(c, (uint32_t)err);
}

static int encloses(const char *folder, const char *item)
{
    char clean[PATH_MAX];
    s32_canonical(folder, clean, sizeof(clean));
    size_t n = strlen(clean);
    if (n == 1) return strcmp(item, "/") != 0;
    return !strncmp(item, clean, n) && item[n] == '/';
}

BRIDGE(b_FSpDetermineIfSpecIsEnclosedByFolder)
{
    int16_t domain = (int16_t)A(c, 0);
    char item[PATH_MAX];
    int16_t err = s32_spec_path(A(c, 2), item, sizeof(item));
    if (err) {
        R32(c, (uint32_t)(int32_t)err);
        return;
    }
    static const int16_t any[] = {kUserDomain, kLocalDomain, kSystemDomain};
    const int16_t *domains = domain == 0 || domain == kOnAppropriateDisk ? any : &domain;
    size_t count = domain == 0 || domain == kOnAppropriateDisk ? 3 : 1;
    int result = 0;
    for (size_t k = 0; k < count && !result; ++k) {
        char folder[PATH_MAX];
        if (s32_folder_lookup(domains[k], A(c, 1), folder, sizeof(folder))) result = encloses(folder, item);
    }
    if (A(c, 3)) gw8(A(c, 3), (uint8_t)result);
    R32(c, noErr);
}

static struct routing *find_routing(uint32_t file_type, uint32_t from)
{
    for (size_t k = 0; k < routing_count; ++k) {
        if (routings[k].file_type == file_type && routings[k].from == from) return &routings[k];
    }
    return NULL;
}

BRIDGE(b_AddFolderRouting)
{
    pthread_mutex_lock(&folders_lock);
    struct routing *r = find_routing(A(c, 0), A(c, 1));
    int16_t err = noErr;
    if (r && !(uint8_t)A(c, 4)) {
        err = duplicateRoutingErr;
    } else {
        if (!r) {
            routings = realloc(routings, (routing_count + 1) * sizeof(*routings));
            r = &routings[routing_count++];
        }
        r->file_type = A(c, 0);
        r->from = A(c, 1);
        r->to = A(c, 2);
        r->flags = A(c, 3);
    }
    pthread_mutex_unlock(&folders_lock);
    R32(c, (uint32_t)(int32_t)err);
}

BRIDGE(b_RemoveFolderRouting)
{
    pthread_mutex_lock(&folders_lock);
    struct routing *r = find_routing(A(c, 0), A(c, 1));
    if (r) {
        size_t k = (size_t)(r - routings);
        memmove(&routings[k], &routings[k + 1], (routing_count - k - 1) * sizeof(*routings));
        --routing_count;
    }
    pthread_mutex_unlock(&folders_lock);
    R32(c, r ? noErr : (uint32_t)routingNotFoundErr);
}

BRIDGE(b_FindFolderRouting)
{
    pthread_mutex_lock(&folders_lock);
    struct routing *r = find_routing(A(c, 0), A(c, 1));
    if (r) {
        if (A(c, 2)) gw32(A(c, 2), r->to);
        if (A(c, 3)) gw32(A(c, 3), r->flags);
    }
    pthread_mutex_unlock(&folders_lock);
    R32(c, r ? noErr : (uint32_t)routingNotFoundErr);
}

BRIDGE(b_GetFolderRoutings)
{
    if ((int32_t)A(c, 2) != ROUTING_SIZE) {
        R32(c, (uint32_t)badRoutingSizeErr);
        return;
    }
    pthread_mutex_lock(&folders_lock);
    if (A(c, 1)) gw32(A(c, 1), (uint32_t)routing_count);
    for (size_t k = 0; A(c, 3) && k < routing_count && k < A(c, 0); ++k) {
        uint32_t out = A(c, 3) + ROUTING_SIZE * (uint32_t)k;
        gw32(out, ROUTING_SIZE);
        gw32(out + 4, routings[k].file_type);
        gw32(out + 8, routings[k].from);
        gw32(out + 12, routings[k].to);
        gw32(out + 16, routings[k].flags);
    }
    pthread_mutex_unlock(&folders_lock);
    R32(c, noErr);
}

BRIDGE(b_FolderManagerRegisterNotificationProc)
{
    uint32_t proc = A(c, 0), refcon = A(c, 1);
    if (!proc) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    pthread_mutex_lock(&folders_lock);
    size_t k = 0;
    while (k < notification_count && (notifications[k].proc != proc || notifications[k].refcon != refcon)) ++k;
    if (k == notification_count) {
        notifications = realloc(notifications, (notification_count + 1) * sizeof(*notifications));
        notifications[notification_count++] = (struct notification){proc, refcon};
    }
    pthread_mutex_unlock(&folders_lock);
    R32(c, noErr);
}

BRIDGE(b_FolderManagerUnregisterNotificationProc)
{
    uint32_t proc = A(c, 0), refcon = A(c, 1);
    int16_t err = paramErr;
    pthread_mutex_lock(&folders_lock);
    for (size_t k = 0; k < notification_count; ++k) {
        if (notifications[k].proc == proc && notifications[k].refcon == refcon) {
            memmove(&notifications[k], &notifications[k + 1], (notification_count - k - 1) * sizeof(*notifications));
            --notification_count;
            err = noErr;
            break;
        }
    }
    pthread_mutex_unlock(&folders_lock);
    R32(c, (uint32_t)(int32_t)err);
}

BRIDGE(b_FolderManagerRegisterCallNotificationProcs)
{
    pthread_mutex_lock(&folders_lock);
    size_t count = notification_count;
    struct notification *copy = malloc((count ? count : 1) * sizeof(*copy));
    memcpy(copy, notifications, count * sizeof(*copy));
    pthread_mutex_unlock(&folders_lock);
    uint32_t result = noErr;
    for (size_t k = 0; k < count && !result; ++k) {
        uint32_t args[3] = {A(c, 0), A(c, 1), copy[k].refcon};
        result = (uint32_t)cpu_call(copy[k].proc, args, 3);
    }
    free(copy);
    R32(c, result);
}

static const struct bridge_def defs[] = {
    BFN("_GetFolderDescriptor", b_GetFolderDescriptor),
    BFN("_GetFolderName", b_GetFolderName),
    BFN("_GetFolderNameUnicode", b_GetFolderNameUnicode),
    BFN("_AddFolderDescriptor", b_AddFolderDescriptor),
    BFN("_RemoveFolderDescriptor", b_RemoveFolderDescriptor),
    BFN("_GetFolderTypes", b_GetFolderTypes),
    BFN("_IdentifyFolder", b_IdentifyFolder),
    BFN("_FindFolderExtended", b_FindFolderExtended),
    BFN("_FSFindFolderExtended", b_FSFindFolderExtended),
    BFN("_FSpDetermineIfSpecIsEnclosedByFolder", b_FSpDetermineIfSpecIsEnclosedByFolder),
    BFN("_AddFolderRouting", b_AddFolderRouting),
    BFN("_RemoveFolderRouting", b_RemoveFolderRouting),
    BFN("_FindFolderRouting", b_FindFolderRouting),
    BFN("_GetFolderRoutings", b_GetFolderRoutings),
    BFN("_FolderManagerRegisterNotificationProc", b_FolderManagerRegisterNotificationProc),
    BFN("_FolderManagerUnregisterNotificationProc", b_FolderManagerUnregisterNotificationProc),
    BFN("_FolderManagerRegisterCallNotificationProcs", b_FolderManagerRegisterCallNotificationProcs),
    BFN("_NewFolderManagerNotificationUPP", bridge_upp_new),
    BFN("_DisposeFolderManagerNotificationUPP", bridge_upp_dispose),
    BFN("_InvokeFolderManagerNotificationUPP", bridge_upp_invoke3),
};

void bridge_carbon_folders_register(void)
{
    bridge_register(defs, sizeof(defs) / sizeof(defs[0]));
}
