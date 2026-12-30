// A program writes a script, forks and starts it, as TextMate runs its bundle commands: the first line may carry options.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

static void run(const char *script)
{
    const char *tmp = getenv("TMPDIR");
    char path[1024], out[256] = "";
    snprintf(path, sizeof(path), "%s/s32_script.XXXXXX", tmp ? tmp : "/tmp");
    int fd = mkstemp(path), in[2], from[2];
    fchmod(fd, S_IRWXU);
    write(fd, script, strlen(script));
    close(fd);
    pipe(in);
    pipe(from);
    pid_t child = fork();
    if (!child) {
        dup2(in[0], 0);
        dup2(from[1], 1);
        close(in[0]), close(in[1]), close(from[0]), close(from[1]);
        execl(path, path, "one two", (char *)NULL);
        _exit(99);
    }
    close(in[0]), close(from[1]);
    write(in[1], "a b c\n", 6);
    close(in[1]);
    size_t n = 0;
    ssize_t got;
    while ((got = read(from[0], out + n, sizeof(out) - 1 - n)) > 0) n += (size_t)got;
    out[n] = 0;
    close(from[0]);
    int status = 0;
    waitpid(child, &status, 0);
    unlink(path);
    printf("exit %d: %s", WEXITSTATUS(status), out);
}

int main(void)
{
    run("#!/bin/sh\nread line; echo \"$1 / $line\"; exit 3\n");
    run("#!/usr/bin/env bash\nread line; echo \"$1 / $line\"\n");
    run("#!/usr/bin/env bash -e\nread line; echo \"$1 / $line\"; false; echo no\n");
    run("#!/usr/bin/env perl -w\nmy $l = <STDIN>; print \"$ARGV[0] / $l\";\n");
    return 0;
}
