// sdk: 10.6
// Authorization Services. The expected values come from the same calls made natively on the host
// with no interaction allowed, so nothing prompts. In a headless run, calls that would prompt or change the
// rights database are documented failures (errAuthorizationDenied), and no right is changed.
// authd identifies its client by opening the client's executable. It cannot open one on some
// external volumes and then answers errAuthorizationInternal to every call. In that case the
// authd block is skipped (with a note on stderr) and only the calls the bridge answers itself are
// checked; run the runtime from an internal disk to check the authd block too.
#include <Security/Authorization.h>
#include <Security/AuthorizationDB.h>
#include <Security/AuthorizationTags.h>
#include <stdio.h>
#include <string.h>

static int mismatches;

static void check(const char *label, long got, long want)
{
    if (got == want) return;
    printf("mismatch %s: got %ld want %ld\n", label, got, want);
    ++mismatches;
}

static void check_set(const char *label, AuthorizationItemSet *set, UInt32 count, const char *first)
{
    if (!set) {
        printf("mismatch %s: no set\n", label);
        ++mismatches;
        return;
    }
    check(label, (long)set->count, (long)count);
    if (first && set->count && (!set->items[0].name || strcmp(set->items[0].name, first))) {
        printf("mismatch %s: first item %s\n", label, set->items[0].name ? set->items[0].name : "(null)");
        ++mismatches;
    }
    if (set->count) {
        check(label, (long)set->items[0].valueLength, 0);
        check(label, (long)set->items[0].flags, 0);
    }
    check(label, (long)AuthorizationFreeItemSet(set), 0);
}

static void authd_block(AuthorizationRef a)
{
    AuthorizationItemSet *info = NULL;
    check("info", (long)AuthorizationCopyInfo(a, NULL, &info), 0);
    check_set("info set", info, 0, NULL);

    AuthorizationExternalForm ext;
    memset(&ext, 0, sizeof(ext));
    check("external", (long)AuthorizationMakeExternalForm(a, &ext), 0);
    int filled = 0;
    for (unsigned k = 0; k < sizeof(ext.bytes); ++k) filled |= ext.bytes[k] != 0;
    check("external filled", filled, 1);
    AuthorizationRef b = NULL;
    check("from external", (long)AuthorizationCreateFromExternalForm(&ext, &b), 0);
    check("from external distinct", b != NULL && b != a, 1);

    AuthorizationRights empty = {0, NULL};
    AuthorizationRights *out = NULL;
    check("copy empty", (long)AuthorizationCopyRights(a, &empty, NULL, kAuthorizationFlagExtendRights, &out), 0);
    check_set("copy empty set", out, 0, NULL);

    AuthorizationItem burn = {"system.burn", 0, NULL, 0};
    AuthorizationRights burn_set = {1, &burn};
    out = NULL;
    check("copy allow right", (long)AuthorizationCopyRights(a, &burn_set, NULL, kAuthorizationFlagExtendRights, &out), 0);
    check_set("copy allow right set", out, 1, "system.burn");

    AuthorizationItem unknown = {"com.example.s32.nonexistent.right", 0, NULL, 0};
    AuthorizationRights unknown_set = {1, &unknown};
    out = NULL;
    check("copy unknown", (long)AuthorizationCopyRights(a, &unknown_set, NULL, kAuthorizationFlagExtendRights, &out),
          errAuthorizationInteractionNotAllowed);
    check("copy unknown out", out != NULL, 0);
    check("copy unknown interactive",
          (long)AuthorizationCopyRights(a, &unknown_set, NULL,
                                        kAuthorizationFlagExtendRights | kAuthorizationFlagInteractionAllowed, &out),
          errAuthorizationDenied);
    check("copy unknown no extend", (long)AuthorizationCopyRights(a, &unknown_set, NULL, 0, &out), errAuthorizationDenied);

    AuthorizationRef x = NULL;
    check("create unknown interactive",
          (long)AuthorizationCreate(&unknown_set, NULL,
                                    kAuthorizationFlagExtendRights | kAuthorizationFlagInteractionAllowed, &x),
          errAuthorizationDenied);
    check("create unknown ref", x != NULL, 0);
    check("create allow right",
          (long)AuthorizationCreate(&burn_set, NULL, kAuthorizationFlagExtendRights | kAuthorizationFlagPreAuthorize, &x), 0);
    check("create allow right ref", x != NULL, 1);

    AuthorizationItem prompt = {kAuthorizationEnvironmentPrompt, 5, "hello", 0};
    AuthorizationEnvironment environment = {1, &prompt};
    AuthorizationRef y = NULL;
    check("create environment", (long)AuthorizationCreate(&empty, &environment, 0, &y), 0);
    check("free refs", (long)AuthorizationFree(b, 0) + AuthorizationFree(x, 0) + AuthorizationFree(y, 0), 0);
}

int main(void)
{
    AuthorizationRef a = NULL;
    OSStatus s = AuthorizationCreate(NULL, NULL, kAuthorizationFlagDefaults, &a);
    if (s == errAuthorizationInternal) fprintf(stderr, "security_auth: authd cannot identify this process; skipped\n");
    else {
        check("create", (long)s, 0);
        check("create ref", a != NULL, 1);
        authd_block(a);
    }
    printf("authd block mismatches %d\n", mismatches);

    AuthorizationItemSet *info = NULL;
    printf("info null ref %d null out %d\n", (int)AuthorizationCopyInfo(NULL, NULL, &info) != 0,
           (int)AuthorizationCopyInfo(a, NULL, NULL));
    printf("external null %d\n", (int)AuthorizationMakeExternalForm(a, NULL));

    FILE *pipe = (FILE *)0x1234;
    char *args[] = {NULL};
    s = AuthorizationExecuteWithPrivileges(a, "/usr/bin/true", kAuthorizationFlagDefaults, args, &pipe);
    printf("execute %d pipe %s\n", (int)s, pipe == (FILE *)0x1234 ? "unchanged" : "changed");
    printf("right set %d\n", (int)AuthorizationRightSet(a, "com.example.s32.right", CFSTR("allow"), NULL, NULL, NULL));
    printf("right remove %d\n", (int)AuthorizationRightRemove(a, "com.example.s32.right"));

    AuthorizationItemSet fake = {0, NULL};
    printf("free null %d foreign %d\n", (int)AuthorizationFreeItemSet(NULL), (int)AuthorizationFreeItemSet(&fake));
    if (a) AuthorizationFree(a, kAuthorizationFlagDefaults);
    return 0;
}
