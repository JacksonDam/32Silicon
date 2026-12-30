/* A program that has just been unpacked is started by a shell, the way programs that unpack others do it. */
#include <libgen.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

static void run(const char *command)
{
    char line[512], *shown = strdup(command);
    fflush(stdout);
    int status = system(command);
    printf("[%s] %d\n", shown, WEXITSTATUS(status));
    FILE *f = popen(command, "r");
    while (f && fgets(line, sizeof(line), f)) printf("  read: %s", line);
    status = pclose(f);
    printf("  %d\n", WEXITSTATUS(status));
    free(shown);
}

int main(int argc, char **argv)
{
    char command[4096], folder[1024];
    if (getenv("UNPACKED")) {
        printf("%s, %d bits", basename(argv[0]), (int)sizeof(void *) * 8);
        for (int k = 1; k < argc; ++k) printf(" <%s>", argv[k]);
        printf(" in %s\n", basename(getcwd(folder, sizeof(folder))));
        return 10 + argc;
    }
    setenv("UNPACKED", "1", 1);
    snprintf(folder, sizeof(folder), "%s/it's unpacked", getenv("TMPDIR"));
    snprintf(command, sizeof(command), "mkdir -p \"%s/bin\" && cp '%s' \"%s/bin/the game\" && cp '%s' \"%s/bin/game\"", folder, argv[0], folder, argv[0], folder);
    if (system(command) || chdir(folder)) return 1;
    run("'bin/the game'");
    run("./bin/the\\ game 'two words' \"$UNPACKED\" three");
    run("cd bin && ./game one; cd .. && \"bin/the game\"");
    run("cd bin; exec ./game a 2>/dev/null");
    run("(NAME=x bin/game b | cat) && echo 'bin/game;' bin/game");
    run("NAME=bin; $NAME/none 2>/dev/null || bin/game");
    run("bin/game >/dev/null & wait");
    run("echo nothing");
    snprintf(command, sizeof(command), "\"%s/bin/the game\" whole path", folder);
    fflush(stdout);
    int status = system(command);
    printf("%d\n", WEXITSTATUS(status));
    return 0;
}
