/* Another runtime in this process, Java's, needs faults as well: its code reads through null pointers on purpose, and it
   stops threads and notices the end of a stack with closed pages. When it starts it installs its handlers over ours and
   passes on what it does not know. Ours go back in front of them, because they leave through a jump, which must not
   happen inside another handler; they offer it whatever is not the program's or the translator's. */
#include "cpu.h"
#include "../record.h"

#include <pthread.h>
#include <string.h>

static const int faults[] = {SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGTRAP};
static const int harmless[] = {SIGPIPE, SIGXFSZ}; /* Java ignores them, but not when somebody has a handler */
enum { FAULTS = sizeof(faults) / sizeof(faults[0]), HARMLESS = sizeof(harmless) / sizeof(harmless[0]) };
enum { ASKED = 0x53334153, REFUSED };

static struct sigaction before[NSIG], theirs[NSIG];

void s32_faults_before_sharing(void)
{
    for (int k = 0; k < FAULTS; ++k) sigaction(faults[k], NULL, &before[faults[k]]);
    for (int k = 0; k < HARMLESS; ++k) {
        int sig = harmless[k];
        sigaction(sig, NULL, &before[sig]);
        if (before[sig].sa_handler == s32_record_default_action(sig)) signal(sig, SIG_DFL);
    }
}

void s32_faults_shared(int started)
{
    for (int k = 0; k < FAULTS; ++k) {
        int sig = faults[k];
        struct sigaction now, ours = before[sig];
        if (sigaction(sig, NULL, &now) || now.sa_sigaction == ours.sa_sigaction) continue;
        if (started) {
            if (ours.sa_handler == SIG_DFL || now.sa_handler == SIG_DFL || now.sa_handler == SIG_IGN) continue;
            theirs[sig] = now;
            /* the kernel ends a process whose main thread's stack is full unless the handler has this */
            ours.sa_flags |= now.sa_flags & SA_ONSTACK;
        }
        sigaction(sig, &ours, NULL);
    }
    if (started) return;
    for (int k = 0; k < HARMLESS; ++k) sigaction(harmless[k], &before[harmless[k]], NULL);
}

int s32_fault_offered(int sig, siginfo_t *info, void *context)
{
    const struct sigaction *a = &theirs[sig];
    if (!a->sa_sigaction || info->si_code == SI_USER) return 0;
    int kept = info->si_errno;
    info->si_errno = ASKED;
    a->sa_sigaction(sig, info, context);
    int taken = info->si_errno != REFUSED;
    info->si_errno = kept;
    return taken;
}

/* The other handler passes the fault on to the one it found, which is the one that asked. */
int s32_fault_came_back(siginfo_t *info)
{
    if (info->si_errno != ASKED) return 0;
    info->si_errno = REFUSED;
    return 1;
}
