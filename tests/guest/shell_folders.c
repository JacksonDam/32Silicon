/* A shell command starts the i386 program that the shell means, and the rest of the command stays as it was. */
#include <libgen.h>
#include <mach-o/dyld.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

static void run(const char *command)
{
    printf("[%s]\n", command);
    int status = system(command);
    printf("  %d\n", WEXITSTATUS(status));
}

int main(int argc, char **argv)
{
    char command[4096], folder[1024], path[1024], whole[1024];
    uint32_t size = sizeof(path);
    setvbuf(stdout, NULL, _IONBF, 0);
    _NSGetExecutablePath(path, &size);
    if (getenv("UNPACKED")) {
        printf("%s, the one in %s", argv[0], basename(dirname(realpath(path, whole))));
        for (int k = 1; k < argc; ++k) printf(" <%s>", argv[k]);
        printf("\n");
        return 0;
    }
    setenv("UNPACKED", "1", 1);
    snprintf(folder, sizeof(folder), "%s/outer", getenv("TMPDIR"));
    snprintf(command, sizeof(command), "mkdir -p '%s/inner' '%s/plain' && cp '%s' '%s/inner/tool' && cp '%s' '%s/tool' && "
             "printf 'echo a script \"$@\"\\n' >'%s/plain/tool' && chmod +x '%s/plain/tool'", folder, folder, path, folder, path, folder, folder, folder);
    if (system(command) || chdir(folder)) return 1;

    run("(cd inner && ./tool one); ./tool two");
    run("(cd inner); (cd plain && (cd ../inner; ./tool one); ./tool two); ./tool three");
    run("cd inner | cat; ./tool one");
    run("cd none 2>/dev/null; ./tool one");
    run("test -d none && cd inner; ./tool one");
    run("test -d none && cd plain; ./tool one");
    run("cd plain; ./tool one");
    run("cd inner\n./tool one");
    run("cd; test -e ./tool || echo not here");

    run("<./tool cat | cmp - ./tool && echo the same");
    run("</dev/null ./tool one");
    run("2>/dev/null ./tool one >&1");
    run("cat ./tool >./copy; cmp ./copy ./tool && ./tool one 2>&1 | cat");
    run("cat >made <<END\n./tool one\nEND\ncat made; ./tool two");
    run("cat <<-'A B' <<END | cat\n\t./tool one\n\tA B\n./tool two\nEND\n./tool three");

    run("if ./tool one; then ./tool two; else ./tool three; fi");
    run("! ./tool one");
    run("{ ./tool one; ./tool two; }");
    run("for f in ./tool 2; do ./tool $f; done");
    run("case ./tool in ./tool) echo matches;; esac");
    run("./tool a\\\nb \\\n c && \\\n./tool two # it's ./tool three\n./tool four");
    run("A=$(echo ./tool) ./tool $(./tool one)");
    run("nice ./tool one");
    return 0;
}
