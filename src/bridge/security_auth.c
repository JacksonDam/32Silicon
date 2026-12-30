#include "security.h"
#include "cfm.h"
#include "format.h"
#include "handles.h"
#include "ls_open.h"
#include "window.h"
#include "../log.h"

#include <Security/Authorization.h>
#include <Security/AuthorizationDB.h>
#include <spawn.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <sys/socket.h>
#include <unistd.h>

#pragma clang diagnostic ignored "-Wdeprecated-declarations"

enum { GUEST_ITEM = 16, GUEST_SET = 8, MAX_ITEMS = 4096 };

struct item_set {
    AuthorizationItemSet set;
    int present;
};

static int set_in(uint32_t g, struct item_set *out)
{
    memset(out, 0, sizeof(*out));
    if (!g) return 1;
    uint32_t count = gr32(g), items = gr32(g + 4);
    if (count > MAX_ITEMS || (count && !items)) return 0;
    out->present = 1;
    out->set.count = count;
    out->set.items = count ? calloc(count, sizeof(AuthorizationItem)) : NULL;
    for (uint32_t k = 0; k < count; ++k) {
        uint32_t a = items + k * GUEST_ITEM;
        out->set.items[k].name = gp(gr32(a));
        out->set.items[k].valueLength = gr32(a + 4);
        out->set.items[k].value = gp(gr32(a + 8));
        out->set.items[k].flags = gr32(a + 12);
    }
    return 1;
}

static const AuthorizationItemSet *set_ptr(const struct item_set *s) { return s->present ? &s->set : NULL; }

static void set_done(struct item_set *s) { free(s->set.items); }

static uint32_t set_out(const AuthorizationItemSet *host)
{
    if (!host) return 0;
    uint32_t count = host->count > MAX_ITEMS ? MAX_ITEMS : host->count;
    size_t size = GUEST_SET + (size_t)count * GUEST_ITEM;
    for (uint32_t k = 0; k < count; ++k) {
        const AuthorizationItem *it = &host->items[k];
        if (it->name) size += strlen(it->name) + 1;
        if (it->value && it->valueLength <= UINT32_MAX) size += it->valueLength;
    }
    uint32_t g = gcalloc(1, size);
    if (!g) return 0;
    uint32_t items = g + GUEST_SET, bytes = items + count * GUEST_ITEM;
    gw32(g, count);
    gw32(g + 4, count ? items : 0);
    for (uint32_t k = 0; k < count; ++k) {
        const AuthorizationItem *it = &host->items[k];
        uint32_t a = items + k * GUEST_ITEM;
        if (it->name) {
            size_t n = strlen(it->name) + 1;
            memcpy(g2h(bytes), it->name, n);
            gw32(a, bytes);
            bytes += (uint32_t)n;
        }
        if (it->value && it->valueLength <= UINT32_MAX) {
            memcpy(g2h(bytes), it->value, it->valueLength);
            gw32(a + 4, (uint32_t)it->valueLength);
            gw32(a + 8, bytes);
            bytes += (uint32_t)it->valueLength;
        }
        gw32(a + 12, it->flags);
    }
    sec_track(g, SEC_AUTH_SET, 0);
    return g;
}

/* A hidden run has nobody to ask. */
static AuthorizationFlags allowed(AuthorizationFlags flags)
{
    return s32_headless() ? flags & ~kAuthorizationFlagInteractionAllowed : flags;
}

static int may_prompt(AuthorizationFlags flags, const AuthorizationItemSet *rights)
{
    return s32_headless() && (flags & kAuthorizationFlagInteractionAllowed) &&
           (flags & (kAuthorizationFlagExtendRights | kAuthorizationFlagPreAuthorize)) && rights && rights->count;
}

static void refused(const char *what)
{
    static atomic_int told;
    if (!atomic_exchange(&told, 1)) s32_warn("the program %s, which a hidden run refuses", what);
}

static OSStatus unprompted(OSStatus status, int prompt)
{
    if (!prompt || status != errAuthorizationInteractionNotAllowed) return status;
    refused("asked for an administrator password");
    return errAuthorizationDenied;
}

BRIDGE(b_AuthorizationCreate)
{
    struct item_set rights, environment;
    if (!set_in(A(c, 0), &rights) || !set_in(A(c, 1), &environment)) {
        R32(c, (uint32_t)errAuthorizationInvalidSet);
        return;
    }
    AuthorizationFlags flags = A(c, 2);
    int prompt = may_prompt(flags, set_ptr(&rights));
    AuthorizationRef ref = NULL;
    OSStatus status = AuthorizationCreate(set_ptr(&rights), set_ptr(&environment),
                                          allowed(flags), A(c, 3) ? &ref : NULL);
    status = unprompted(status, prompt);
    if (status == errAuthorizationSuccess && A(c, 3)) gw32(A(c, 3), handle_for_opaque(ref));
    else if (ref) AuthorizationFree(ref, kAuthorizationFlagDefaults);
    set_done(&rights);
    set_done(&environment);
    R32(c, (uint32_t)status);
}

static OSStatus copy_rights(const struct gcall *c, uint32_t *out)
{
    struct item_set rights, environment;
    if (!set_in(A(c, 1), &rights) || !set_in(A(c, 2), &environment)) return errAuthorizationInvalidSet;
    AuthorizationFlags flags = A(c, 3);
    int prompt = may_prompt(flags, set_ptr(&rights));
    AuthorizationRights *granted = NULL;
    OSStatus status = AuthorizationCopyRights(handle_host(A(c, 0)), set_ptr(&rights), set_ptr(&environment),
                                              allowed(flags), out ? &granted : NULL);
    status = unprompted(status, prompt);
    if (granted) {
        if (status == errAuthorizationSuccess && out) *out = set_out(granted);
        AuthorizationFreeItemSet(granted);
    }
    set_done(&rights);
    set_done(&environment);
    return status;
}

BRIDGE(b_AuthorizationCopyRights)
{
    uint32_t granted = 0;
    const OSStatus status = copy_rights(c, A(c, 4) ? &granted : NULL);
    if (granted) gw32(A(c, 4), granted);
    R32(c, (uint32_t)status);
}

struct answered {
    uint32_t block, granted;
    OSStatus status;
};

static void tell_answered(void *opaque)
{
    struct answered *a = opaque;
    if (!gthread_current()) gthread_attach_sized(512 * 1024);
    const uint32_t args[3] = {a->block, (uint32_t)a->status, a->granted};
    cpu_call(gr32(a->block + 12), args, 3);
    s32_block_release(a->block);
    free(a);
}

BRIDGE(b_AuthorizationCopyRightsAsync)
{
    struct answered *a = A(c, 4) ? calloc(1, sizeof(*a)) : NULL;
    if (!a) return;
    a->block = s32_block_copy(A(c, 4));
    a->status = copy_rights(c, &a->granted);
    dispatch_async_f(dispatch_get_global_queue(QOS_CLASS_DEFAULT, 0), a, tell_answered);
}

BRIDGE(b_AuthorizationCopyInfo)
{
    if (!A(c, 2)) {
        R32(c, (uint32_t)errAuthorizationInvalidPointer);
        return;
    }
    AuthorizationItemSet *info = NULL;
    OSStatus status = AuthorizationCopyInfo(handle_host(A(c, 0)), AS(c, 1), &info);
    if (info) {
        if (status == errAuthorizationSuccess) gw32(A(c, 2), set_out(info));
        AuthorizationFreeItemSet(info);
    }
    R32(c, (uint32_t)status);
}

BRIDGE(b_AuthorizationFreeItemSet)
{
    uint32_t set = A(c, 0);
    if (!set) {
        R32(c, errAuthorizationSuccess);
        return;
    }
    if (!sec_untrack(set, SEC_AUTH_SET, NULL)) {
        R32(c, (uint32_t)errAuthorizationInvalidSet);
        return;
    }
    gfree(set);
    R32(c, errAuthorizationSuccess);
}

BRIDGE(b_AuthorizationMakeExternalForm)
{
    if (!A(c, 1)) {
        R32(c, (uint32_t)errAuthorizationInvalidPointer);
        return;
    }
    R32(c, (uint32_t)AuthorizationMakeExternalForm(handle_host(A(c, 0)), g2h(A(c, 1))));
}

BRIDGE(b_AuthorizationCreateFromExternalForm)
{
    if (!A(c, 0) || !A(c, 1)) {
        R32(c, (uint32_t)errAuthorizationInvalidPointer);
        return;
    }
    AuthorizationRef ref = NULL;
    OSStatus status = AuthorizationCreateFromExternalForm(g2h(A(c, 0)), &ref);
    if (status == errAuthorizationSuccess) gw32(A(c, 1), handle_for_opaque(ref));
    R32(c, (uint32_t)status);
}

/* S32_ADMIN=plain, for tests: the tool runs with the rights the program has. */
static OSStatus run_plain(const char *path, char **args, FILE **out)
{
    size_t n = 0;
    int ends[2];
    while (args[n]) ++n;
    char **argv = calloc(n + 2, sizeof(*argv));
    if (!argv) return errAuthorizationInternal;
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, ends)) {
        free(argv);
        return errAuthorizationToolExecuteFailure;
    }
    argv[0] = (char *)path;
    memcpy(argv + 1, args, n * sizeof(*argv));
    posix_spawn_file_actions_t actions;
    posix_spawn_file_actions_init(&actions);
    posix_spawn_file_actions_adddup2(&actions, ends[1], 0);
    posix_spawn_file_actions_adddup2(&actions, ends[1], 1);
    posix_spawn_file_actions_addclose(&actions, ends[0]);
    posix_spawn_file_actions_addclose(&actions, ends[1]);
    pid_t pid;
    char *bare[] = {NULL};
    int err = posix_spawn(&pid, path, &actions, NULL, argv, bare);
    posix_spawn_file_actions_destroy(&actions);
    free(argv);
    close(ends[1]);
    if (!err && out) *out = fdopen(ends[0], "r+");
    else close(ends[0]);
    return err ? errAuthorizationToolExecuteFailure : errAuthorizationSuccess;
}

BRIDGE(b_AuthorizationExecuteWithPrivileges)
{
    const char *path = AS(c, 1), *setting = getenv("S32_ADMIN");
    int plain = setting && !strcmp(setting, "plain");
    if (s32_headless() && !plain) {
        refused("wanted to run a tool with administrator rights");
        R32(c, (uint32_t)errAuthorizationDenied);
        return;
    }
    if (!path) {
        R32(c, (uint32_t)errAuthorizationInvalidPointer);
        return;
    }
    uint32_t vector = A(c, 3), n = 0;
    while (vector && n < MAX_ITEMS && gr32(vector + 4 * n)) ++n;
    char **args = calloc(n + 1, sizeof(*args)), **tool = NULL;
    for (uint32_t k = 0; args && k < n; ++k) args[k] = gp(gr32(vector + 4 * k));
    int guest = args && s32_is_guest_program(path);
    if (guest) tool = s32_tool_arguments(path, args);
    FILE *pipe = NULL, **out = A(c, 4) ? &pipe : NULL;
    OSStatus status = errAuthorizationInternal;
    if (args && (!guest || tool)) {
        const char *run = guest ? "/usr/bin/env" : path;
        char **with = guest ? tool : args;
        status = plain ? run_plain(run, with, out)
                       : AuthorizationExecuteWithPrivileges(handle_host(A(c, 0)), run, A(c, 2), with, out);
    }
    if (status == errAuthorizationSuccess && out) gw32(A(c, 4), bridge_guest_file(pipe));
    for (char **item = tool; item && *item; ++item) free(*item);
    free(tool);
    free(args);
    R32(c, (uint32_t)status);
}

BRIDGE(b_AuthorizationDenied) { R32(c, (uint32_t)errAuthorizationDenied); }

static const struct bridge_def defs[] = {
    BFN("_AuthorizationCreate", b_AuthorizationCreate),
    BFN("_AuthorizationCopyRights", b_AuthorizationCopyRights),
    BFN("_AuthorizationCopyRightsAsync", b_AuthorizationCopyRightsAsync),
    BFN("_AuthorizationCopyInfo", b_AuthorizationCopyInfo),
    BFN("_AuthorizationFreeItemSet", b_AuthorizationFreeItemSet),
    BFN("_AuthorizationMakeExternalForm", b_AuthorizationMakeExternalForm),
    BFN("_AuthorizationCreateFromExternalForm", b_AuthorizationCreateFromExternalForm),
    BFN("_AuthorizationExecuteWithPrivileges", b_AuthorizationExecuteWithPrivileges),
    BFN("_AuthorizationRightSet", b_AuthorizationDenied),
    BFN("_AuthorizationRightRemove", b_AuthorizationDenied),
};

void sec_auth_register(void) { bridge_register(defs, sizeof(defs) / sizeof(defs[0])); }
