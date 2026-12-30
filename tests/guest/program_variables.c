#include <crt_externs.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* old start files keep these in the program, and libraries look at them before the start file has run */
int NXArgc;
char **NXArgv, **environ;
const char *__progname;

static int has(const char *entry)
{
    for (char **item = environ; item && *item; ++item)
        if (!strncmp(*item, entry, strlen(entry))) return 1;
    return 0;
}

__attribute__((constructor)) static void early(void)
{
    printf("early: argc %d argv %d home %d name %s\n", NXArgc, NXArgv && NXArgv[0], has("HOME="), __progname && !strncmp(__progname, "program_variables", 17) ? "right" : "wrong");
    setenv("SET_EARLY", "1", 1);
}

int main(int argc, char **argv)
{
    printf("same places: %d %d %d\n", _NSGetArgc() == &NXArgc, _NSGetArgv() == &NXArgv, _NSGetEnviron() == &environ);
    printf("argc %d argv %d early %d\n", argc == NXArgc, argv[0] && !strcmp(argv[0], NXArgv[0]), has("SET_EARLY=1"));
    setenv("SET_LATE", "2", 1);
    unsetenv("SET_EARLY");
    printf("late %d early %d\n", has("SET_LATE=2"), has("SET_EARLY"));
    return 0;
}
