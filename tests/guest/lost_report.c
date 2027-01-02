/* What 32Silicon says when a program that handles its faults goes to an address without code. */
#include <setjmp.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ucontext.h>

static sigjmp_buf back;
static volatile unsigned went, address;

static void handler(int sig, siginfo_t *info, void *context)
{
    ucontext_t *uc = context;
    went = uc->uc_mcontext->__ss.__eip;
    address = (unsigned)info->si_addr;
    siglongjmp(back, 1);
}

static void __attribute__((noinline)) calls(unsigned to) { __asm__ volatile("call *%0" : : "r"(to) : "eax", "ecx", "edx", "memory"); }
static void __attribute__((noinline)) jumps(unsigned to) { __asm__ volatile("movl $0, -4(%%esp); jmp *%0" : : "r"(to) : "memory"); }
static void __attribute__((noinline)) returns(unsigned to) { __asm__ volatile("pushl %0; ret" : : "r"(to) : "memory"); }
static void __attribute__((noinline)) empty(void) { __asm__ volatile(""); }

/* what a frame held before is taken for code once a call in it has returned */
static void __attribute__((noinline)) strays(unsigned to)
{
    static unsigned char bytes[8] = {0xe8};
    unsigned rel = to - (unsigned)(bytes + 5);
    memcpy(bytes + 1, &rel, 4);
    __asm__ volatile("subl $32, %%esp; call *%1; addl $32, %%esp; jmp *%0" : : "S"(bytes), "D"(empty) : "eax", "ecx", "edx", "memory");
}

static void sends(int sig, siginfo_t *info, void *context) { ((ucontext_t *)context)->uc_mcontext->__ss.__eip = 0xcdeff4b1u; }

int main(int argc, char **argv)
{
    static void (*const ways[])(unsigned) = {strays, calls, returns, jumps};
    struct sigaction action;
    memset(&action, 0, sizeof(action));
    action.sa_sigaction = handler;
    action.sa_flags = SA_SIGINFO;
    const char *test = getenv("S32_TEST_LOST");
    if (test) {
        sigaction(SIGSEGV, &action, NULL);
        sigaction(SIGBUS, &action, NULL);
        if (*test == '2') {
            action.sa_sigaction = sends;
            sigaction(SIGUSR1, &action, NULL);
            if (!sigsetjmp(back, 1)) raise(SIGUSR1);
            return 0;
        }
        for (int k = 0; k < 40; ++k) {
            if (!sigsetjmp(back, 1)) ways[k % 4](0xcdeff4b1u);
            if (went != 0xcdeff4b1u || address != went) printf("went to %08x\n", went);
        }
        if (!sigsetjmp(back, 1)) *(volatile int *)0xcdeff000u = 1;
        printf("handled, %s\n", went > 0x1000 && went < 0x100000 ? "the last one in the code" : "wrong");
        return 0;
    }
    char runtime[1024] = "", command[4096], line[1024];
    FILE *f = popen("ps -o comm= -p $PPID", "r");
    if (!f || !fgets(runtime, sizeof(runtime), f)) return 1;
    pclose(f);
    runtime[strcspn(runtime, "\n")] = 0;
    snprintf(command, sizeof(command), "S32_TEST_LOST=1 '%s' '%s' 2>&1", runtime, argv[0]);
    f = popen(command, "r");
    int stack = 0, code = 0, newest = 0, quiet = 0;
    while (f && fgets(line, sizeof(line), f)) {
        char *at = strstr(line, "guest fault: ");
        if (at) printf("%s", at);
        if ((at = strstr(line, "return address at esp")) && strstr(at, "_strays+")) printf("%.24s in _strays\n", at);
        if (strstr(line, "last code translated: ") && (strstr(line, "_strays.bytes") || strstr(line, "_calls") || strstr(line, "_returns"))) ++newest;
        if (strstr(line, "backend: ") && !strstr(line, "translator") && !strstr(line, "interpreter")) ++newest;
        if ((at = strstr(line, "[esp]=")) && (at = strchr(line, '_'))) printf("called from %.*s\n", (int)strcspn(at, "+"), at);
        if (strstr(line, "eip=cdeff4b1") || strstr(line, "went to") || strstr(line, "handled")) printf("%s", line);
        stack += strstr(line, "stack from") != NULL;
        quiet += strstr(line, "no signal ended") != NULL;
        code += strlen(line) > 40 && !strncmp(line, "    0", 5);
    }
    printf("ended %d, stack %d, code %d, newest %d, without a signal %d\n", f ? pclose(f) >> 8 : -1, stack, code >= 3, newest, quiet);
    command[14] = '2';
    f = popen(command, "r");
    while (f && fgets(line, sizeof(line), f)) {
        char *at = strstr(line, "the last of ");
        if (at) printf("%.*s\n", (int)strcspn(at, "w"), at), printf("%.20s\n", strstr(at, "went on"));
    }
    if (f) pclose(f);
    return 0;
}
