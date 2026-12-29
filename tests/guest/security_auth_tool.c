// sdk: 10.6
// AuthorizationExecuteWithPrivileges with S32_ADMIN=plain: the tool runs with the program's rights, nothing prompts.
#include <Security/Authorization.h>
#include <stdio.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

static int tool(int argc, char **argv)
{
    char line[64] = "";
    const char *name = strrchr(argv[0], '/');
    printf("%d bits, name %s, %d arguments:", (int)sizeof(void *) * 8, name && strstr(name, "security_auth_tool") ? "right" : argv[0], argc - 2);
    for (int k = 2; k < argc; ++k) printf(" [%s]", argv[k]);
    printf("\n");
    fflush(stdout);
    if (fgets(line, sizeof(line), stdin)) printf("heard %s", line);
    return 7;
}

static void run(const char *path, char **args, const char *say)
{
    FILE *pipe = NULL;
    char line[256];
    int status = 0;
    OSStatus s = AuthorizationExecuteWithPrivileges(NULL, path, kAuthorizationFlagDefaults, args, &pipe);
    printf("status %d pipe %d\n", (int)s, pipe != NULL);
    if (s || !pipe) return;
    if (say) {
        fputs(say, pipe);
        fflush(pipe);
    }
    while (fgets(line, sizeof(line), pipe)) printf("  %s", line);
    fclose(pipe);
    printf("  waited %d exit %d\n", wait(&status) > 0, WEXITSTATUS(status));
}

int main(int argc, char **argv)
{
    if (argc > 1 && !strcmp(argv[1], "--tool")) return tool(argc, argv);
    char *words[] = {"one", "two words", NULL}, *again[] = {"--tool", "a=b", "two words", "", NULL}, *none[] = {NULL};
    int status = 0;
    run("/bin/echo", words, NULL);
    run(argv[0], again, "hello\n");
    run("/no/such/tool", none, NULL);
    printf("without a pipe %d", (int)AuthorizationExecuteWithPrivileges(NULL, "/usr/bin/true", 0, none, NULL));
    printf(" waited %d", wait(&status) > 0);
    printf(" exit %d\n", WEXITSTATUS(status));
    return 0;
}
