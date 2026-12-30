#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define CONTROLLER 0x0123456789abcdefull

typedef struct {
    bool state, active;
} digital_t;

typedef struct {
    int mode;
    float x, y;
    bool active;
} analog_t;

typedef struct {
    float values[10];
} motion_t;

static int connected(void *self, uint64_t *out)
{
    out[0] = CONTROLLER;
    return 1;
}

static digital_t digital(void *self, uint64_t controller, uint64_t action)
{
    return (digital_t){controller == CONTROLLER && action == 7, controller == CONTROLLER && action == 8};
}

static analog_t analog(void *self, uint64_t controller, uint64_t action)
{
    return (analog_t){(int)action, 0.5f, -0.25f, controller == CONTROLLER};
}

static motion_t motion(void *self, uint64_t controller)
{
    motion_t m;
    for (int k = 0; k < 10; ++k) m.values[k] = controller == CONTROLLER ? (float)(k + 1) : -1.0f;
    return m;
}

static void *methods[48] = {[6] = connected, [17] = digital, [21] = analog, [29] = motion};
static struct {
    void **vtable;
} input = {methods};

#pragma pack(push, 4)
typedef struct {
    uint64_t id;
    int32_t result, type;
    uint32_t creator, consumer;
    char title[129], description[8000];
    uint64_t owner;
    uint32_t created, updated, added;
    int32_t visibility;
    bool banned, accepted, truncated;
    char tags[1025];
    uint64_t file, preview;
    char name[260];
    int32_t size, preview_size;
    char url[256];
    uint32_t up, down;
    float score;
    uint32_t children;
} details_t;

typedef struct {
    uint64_t user;
    int32_t rank, score, details;
    uint64_t file;
} entry_t;

typedef struct {
    const char **strings;
    int32_t count;
} strings_t;
#pragma pack(pop)

enum { UGC_SET_TAGS = 20, LEADERBOARD_ENTRY = 30, GET_ACHIEVEMENT = 6, SET_ACHIEVEMENT = 7, MAKE_BOARD = 22, FIND_BOARD = 23, UPLOAD_SCORE = 31, ATTACH = 32, SET_USER_STAT = 4, SET_USER_ACHIEVEMENT = 7, STORE_USER = 9, FILE_DETAILS = 23, PUBLISH = 27, VOICE = 10 };

static bool query_result(void *self, uint64_t query, uint32_t index, details_t *d)
{
    if (query != 77 || index != 1) return false;
    memset(d, 0, sizeof(*d));
    d->id = 0x1122334455667788ull;
    strcpy(d->title, "A mod");
    d->owner = 0x0110000100000001ull;
    d->updated = 1234;
    strcpy(d->tags, "Map,Sound");
    d->file = 0x8877665544332211ull;
    strcpy(d->name, "mod.zip");
    d->size = 4096;
    d->score = 0.75f;
    d->children = 3;
    return true;
}

static bool set_tags(void *self, uint64_t update, const strings_t *tags)
{
    return update == 78 && tags->count == 2 && !strcmp(tags->strings[0], "Map") && !strcmp(tags->strings[1], "Units");
}

static bool leaderboard_entry(void *self, uint64_t entries, int index, entry_t *e, int32_t *details, int room)
{
    *e = (entry_t){0x0110000100000002ull, index + 1, 5000, 2, 0xabcdef0123456789ull};
    for (int k = 0; k < room && k < 2; ++k) details[k] = 10 * (k + 1);
    return entries == 79;
}

static bool file_details(void *self, uint64_t file, uint32_t *app, char **name, int32_t *size, uint64_t *owner)
{
    static char text[] = "shared.dat";
    *app = 480;
    *name = text;
    *size = 99;
    *owner = 0x0110000100000003ull;
    return file == 80;
}

static uint64_t publish(void *self, const char *file, const char *preview, uint32_t app, const char *title,
                        const char *description, int visibility, const strings_t *tags, int type)
{
    printf("published %s %s %u %s %s %d [%s] %d\n", file, preview, app, title, description, visibility,
           tags && tags->count == 1 ? tags->strings[0] : "none", type);
    fflush(stdout);
    return 0x5566778899ull;
}

static int voice(void *self, bool compressed, void *data, uint32_t room, uint32_t *written, bool raw, void *raw_data,
                 uint32_t raw_room, uint32_t *raw_written, uint32_t rate)
{
    memcpy(data, "voice", 6);
    *written = room;
    memcpy(raw_data, "raw", 4);
    *raw_written = raw_room + rate;
    return compressed && !raw ? 3 : 4;
}

static void *ugc_methods[48], *stats_methods[48], *storage_methods[48], *user_methods[48], *server_stats_methods[16];
static struct {
    void **vtable;
} ugc = {ugc_methods}, stats = {stats_methods}, storage = {storage_methods}, user = {user_methods}, server_stats = {server_stats_methods};

typedef struct {
    char key[256], value[256];
} filter_t;

typedef struct {
    void **vtable;
} object_t;

typedef struct {
    uint32_t words[5];
} address_t;

enum { DETAILS = 372, DETAILS_MAP = 48, PUBLIC_IP = 36 };

static int list;
static char server[DETAILS];

static void *request_list(void *self, uint32_t app, const filter_t **filters, uint32_t count, object_t *response)
{
    printf("app %u", app);
    for (uint32_t k = 0; k < count; ++k) printf(", %s = %s", (*filters)[k].key, (*filters)[k].value);
    printf("\n");
    fflush(stdout);
    ((void (*)(void *, void *, int))response->vtable[0])(response, &list, 0);
    ((void (*)(void *, void *, int))response->vtable[1])(response, &list, 1);
    ((void (*)(void *, void *, int))response->vtable[2])(response, &list, 2);
    return &list;
}

static void release_list(void *self, void *request)
{
    printf("released %d\n", request == &list);
    fflush(stdout);
}

static void *server_details(void *self, void *request, int index)
{
    if (request != &list || index) return NULL;
    strcpy(server + DETAILS_MAP, "de_dust2");
    return server;
}

static int ping_server(void *self, uint32_t ip, uint16_t port, object_t *response)
{
    ((void (*)(void *, void *))response->vtable[0])(response, server_details(self, &list, 0));
    ((void (*)(void *))response->vtable[1])(response);
    return (int)(ip + port);
}

static int player_details(void *self, uint32_t ip, uint16_t port, object_t *response)
{
    ((void (*)(void *, const char *, int, float))response->vtable[0])(response, "Someone", 12, 34.5f);
    ((void (*)(void *))response->vtable[1])(response);
    ((void (*)(void *))response->vtable[2])(response);
    return 5;
}

static int server_rules(void *self, uint32_t ip, uint16_t port, object_t *response)
{
    ((void (*)(void *, const char *, const char *))response->vtable[0])(response, "sv_gravity", "800");
    ((void (*)(void *))response->vtable[1])(response);
    ((void (*)(void *))response->vtable[2])(response);
    return 6;
}

static address_t public_address(void *self) { return (address_t){{0x7f000001, 2, 3, 4, 0}}; }

static void *servers_methods[] = {[0] = request_list, [6] = release_list, [7] = server_details,
                                  [13] = ping_server, [14] = player_details, [15] = server_rules};
static void *game_server_methods[64] = {[PUBLIC_IP] = public_address};
static object_t servers = {servers_methods}, game_server = {game_server_methods};

#pragma pack(push, 4)
typedef struct {
    uint32_t browser;
    const char *url, *post;
    bool redirect;
    const char *title;
    bool fresh;
} url_changed_t;

typedef struct {
    uint32_t browser;
    const char *picture;
    uint32_t wide, tall, rest[8];
} needs_paint_t;

typedef struct {
    int32_t user, id;
    void *data;
    int32_t size;
} message_t;
#pragma pack(pop)

bool Steam_BGetCallback(int pipe, message_t *message)
{
    static url_changed_t changed;
    static needs_paint_t paint;
    static int next;
    changed = (url_changed_t){9, "http://example.com/", NULL, true, "A page", true};
    paint = (needs_paint_t){9, "blueblackred ", 2, 1, {7}};
    switch (next++) {
    case 0: *message = (message_t){1, 4505, &changed, sizeof(changed)}; return true;
    case 1: *message = (message_t){1, 4502, &paint, sizeof(paint)}; return true;
    default: return false;
    }
}

bool Steam_FreeLastCallback(int pipe) { return true; }

static bool set_achievement(void *self, const char *name)
{
    printf("Steam unlocks %s\n", name);
    fflush(stdout);
    return true;
}

static bool get_achievement(void *self, const char *name, bool *has)
{
    *has = !strcmp(name, "FIRST");
    return true;
}

static uint64_t upload_score(void *self, uint64_t board, int method, int score, const int *details, int count)
{
    printf("Steam takes the score %d\n", score);
    fflush(stdout);
    return 5;
}

static uint64_t make_board(void *self, const char *name, int sort, int display)
{
    printf("Steam makes the board %s\n", name);
    fflush(stdout);
    return 6;
}

static uint64_t find_board(void *self, const char *name)
{
    printf("Steam looks for the board %s\n", name);
    fflush(stdout);
    return 7;
}

static uint64_t attach(void *self, uint64_t board, uint64_t file)
{
    printf("Steam attaches %llu to the score\n", (unsigned long long)file);
    fflush(stdout);
    return 8;
}

static bool set_user_stat(void *self, uint64_t player, const char *name, int value)
{
    printf("Steam sets %s of a player\n", name);
    fflush(stdout);
    return true;
}

static bool set_user_achievement(void *self, uint64_t player, const char *name)
{
    printf("Steam unlocks %s for a player\n", name);
    fflush(stdout);
    return true;
}

static uint64_t store_user(void *self, uint64_t player)
{
    printf("Steam stores a player's statistics\n");
    fflush(stdout);
    return 9;
}

static uint32_t subscribed(void *self) { return 2; }

static uint32_t subscribed_items(void *self, uint64_t *items, uint32_t room)
{
    for (uint32_t k = 0; k < room && k < 2; ++k) items[k] = 0x1234567890ull + k;
    return room < 2 ? room : 2;
}

static void *workshop(const char *version)
{
    static void *late_methods[96] = {[70] = subscribed, [71] = subscribed_items};
    static struct {
        void **vtable;
    } late = {late_methods};
    if (!strcmp(version, "STEAMUGC_INTERFACE_VERSION017")) return &late;
    ugc_methods[3] = query_result;
    ugc_methods[UGC_SET_TAGS] = set_tags;
    stats_methods[LEADERBOARD_ENTRY] = leaderboard_entry;
    stats_methods[GET_ACHIEVEMENT] = get_achievement;
    stats_methods[SET_ACHIEVEMENT] = set_achievement;
    stats_methods[MAKE_BOARD] = make_board;
    stats_methods[FIND_BOARD] = find_board;
    stats_methods[UPLOAD_SCORE] = upload_score;
    stats_methods[ATTACH] = attach;
    server_stats_methods[SET_USER_STAT] = set_user_stat;
    server_stats_methods[SET_USER_ACHIEVEMENT] = set_user_achievement;
    server_stats_methods[STORE_USER] = store_user;
    storage_methods[FILE_DETAILS] = file_details;
    storage_methods[PUBLISH] = publish;
    user_methods[VOICE] = voice;
    if (!strcmp(version, "STEAMUGC_INTERFACE_VERSION003")) return &ugc;
    if (!strcmp(version, "STEAMUSERSTATS_INTERFACE_VERSION011")) return &stats;
    if (!strcmp(version, "SteamGameServerStats001")) return &server_stats;
    if (!strcmp(version, "STEAMREMOTESTORAGE_INTERFACE_VERSION012")) return &storage;
    if (!strcmp(version, "SteamUser017")) return &user;
    if (!strcmp(version, "SteamMatchMakingServers002")) return &servers;
    if (!strcmp(version, "SteamGameServer013")) return &game_server;
    return NULL;
}

void *CreateInterface(const char *version, int *status)
{
    void *found = !version ? NULL : !strcmp(version, "SteamInput006") ? (void *)&input : workshop(version);
    if (status) *status = !found;
    return found;
}
