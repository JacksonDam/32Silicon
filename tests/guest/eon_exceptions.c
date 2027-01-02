/* The log names the last Windows exceptions of a program made with eON: what was thrown, its text, and who threw it. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

enum { CPP = 0xe06d7363, MAGIC = 0x19930520 };

struct record {
    unsigned code, flags;
    struct record *next;
    void *address;
    unsigned count, parameters[15];
};

static int raised;
static unsigned last_code;

__attribute__((noinline, used)) void note(const struct record *r)
{
    last_code = r->code;
    ++raised;
}

#ifndef WITHOUT_RECORD
/* starts with instructions of 1, 2 and 5 bytes */
__asm__(".globl _RtlRaiseException\n_RtlRaiseException:\n\tpushl %ebp\n\tpushl $7\n\tmovl $0x12345678, %ecx\n\tpushl $0x1234567\n\tmovl %esp, %ebp\n"
        "\tcmpl $0x12345678, %ecx\n\tjne 1f\n\tcmpl $0x1234567, (%ebp)\n\tjne 1f\n\tcmpl $7, 4(%ebp)\n\tjne 1f\n"
        "\tsubl $12, %esp\n\tpushl 16(%ebp)\n\tcall _note\n\taddl $16, %esp\n1:\taddl $8, %esp\n\tpopl %ebp\n\tret $4\n");
__attribute__((stdcall)) void RtlRaiseException(struct record *);
#else
#define RtlRaiseException note
#endif

__attribute__((stdcall, noinline)) void eON_RaiseException(unsigned code, unsigned flags, unsigned count, const unsigned *parameters)
{
    struct record r = {code, flags, NULL, NULL, count, {0}};
    for (unsigned k = 0; k < count && k < 15; ++k) r.parameters[k] = parameters[k];
    RtlRaiseException(&r);
}

/* through a pointer, so that the compiler keeps every parameter */
static __attribute__((stdcall)) void (*volatile raise_one)(unsigned, unsigned, unsigned, const unsigned *) = eON_RaiseException;

/* what Microsoft's compiler writes beside a throw */
struct type { const void *table; void *spare; char name[32]; };
struct catchable { unsigned kind; const struct type *type; int place[3], size; void *copy; };
struct catchables { int count; const struct catchable *first; };
struct throw_info { unsigned kind; void *destroy, *compatible; const struct catchables *types; };

static const struct type text_type = {NULL, NULL, ".PA_W"}, class_type = {NULL, NULL, ".?AVbad_alloc@std@@"};
static const struct catchable text_catch = {1, &text_type, {0, -1, 0}, 4, NULL}, class_catch = {0, &class_type, {0, -1, 0}, 12, NULL};
static const struct catchables text_types = {1, &text_catch}, class_types = {1, &class_catch};
static const struct throw_info text_info = {0, NULL, NULL, &text_types}, class_info = {0, NULL, NULL, &class_types};

static __attribute__((noinline)) int throws(const void *object, const struct throw_info *info)
{
    const unsigned parameters[] = {MAGIC, (unsigned)object, (unsigned)info};
    int before = raised;
    raise_one(CPP, 1, 3, parameters);
    return raised - before;
}

static int act(void)
{
    static const unsigned short text[] = {'N', 'o', ' ', 's', 'u', 'c', 'h', ' ', 'm', 'a', 'p', 0};
    static const unsigned short *const thrown = text;
    static const struct { const void *table; const char *what; int owned; } exception = {NULL, "bad allocation", 0};
    unsigned fault[] = {1, 0x1234};
    int sum = 0;
    raise_one(0x11111111, 0, 0, NULL); /* not among the last three */
    sum += throws(&thrown, &text_info);
    sum += throws(&exception, &class_info);
    raise_one(0x406d1388, 0, 0, NULL); /* a thread's name, which is none */
    raise_one(0xc0000005, 0, 2, fault);
    return sum == 2 && raised == 5 && last_code == 0xc0000005 ? 3 : 4;
}

int main(int argc, char **argv)
{
    if (argc == 2 && !strcmp(argv[1], "go")) exit(act());
    char runtime[1024] = "", command[4096], folder[1024], base[900], line[4096];
    FILE *f = popen("ps -o comm= -p $PPID", "r");
    if (!f || !fgets(runtime, sizeof(runtime), f)) return 1;
    pclose(f);
    runtime[strcspn(runtime, "\n")] = 0;
    if (!realpath(getenv("TMPDIR"), base)) return 2;
    snprintf(folder, sizeof(folder), "%s/Windows game", base);
    snprintf(command, sizeof(command), "mkdir -p '%s/32Silicon' && cp '%s' '%s/32Silicon/game' && ln -s '%s' '%s/game'", folder, argv[0], folder, runtime, folder);
    if (system(command)) return 3;
    unsetenv("S32_NO_LOG_FILE");
    unsetenv("S32_RECORD");
    unsetenv("S32_RECORD_PID");
    snprintf(command, sizeof(command), "'%s/game' go >/dev/null 2>&1", folder);
    int status = system(command);
    printf("status %d\n", WEXITSTATUS(status));
    snprintf(base, sizeof(base), "%s/Library/Logs/32Silicon/Windows game.log", getenv("HOME"));
    f = fopen(base, "r");
    for (int raising = 0; f && fgets(line, sizeof(line), f);) {
        char *number = strstr(line, ", its number"), *flags = strstr(line, ", flags");
        if (number && flags) {
            raising = 1;
            if (strstr(line, "19930520")) strcpy(strstr(line, "19930520") + 8, "\n");
            printf("%.*s%s", (int)(number - line), line, flags);
        } else if (strstr(line, "C++ exception") || strstr(line, "with the text")) printf("%s", line);
        else if (raising && (strstr(line, " _throws") || strstr(line, " _act"))) printf("    from %s\n", strstr(line, " _throws") ? "throws" : "act"), raising = 0;
    }
    if (f) fclose(f);
    return 0;
}
