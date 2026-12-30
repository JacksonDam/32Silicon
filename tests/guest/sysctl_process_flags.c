// sdk: 10.6
// The flags of processes: what they meant for a 32-bit program, not what they mean on the system it runs on.
#include <libproc.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/sysctl.h>
#include <sys/wait.h>
#include <unistd.h>

static void show(const char *who, int pid)
{
    static const struct { const char *name; int bit; } flags[] = {
        {"64-bit", P_LP64}, {"stopped and continued", P_CONTINUED}, {"traced", P_TRACED}, {"exiting", P_WEXIT}, {"called exec", P_EXEC},
        {"translated", P_TRANSLATED}, {"reserved", P_RESV3 | P_RESV5 | P_RESV7 | P_RESV9 | P_RESV10 | P_RESV11}, {"TBE", P_TBE}};
    struct kinfo_proc info;
    size_t size = sizeof(info);
    int mib[4] = {CTL_KERN, KERN_PROC, KERN_PROC_PID, pid};
    memset(&info, 0, sizeof(info));
    printf("%s: %d", who, sysctl(mib, 4, &info, &size, NULL, 0));
    for (int k = 0; k < (int)(sizeof(flags) / sizeof(flags[0])); ++k) printf(", %s %d", flags[k].name, (info.kp_proc.p_flag & flags[k].bit) != 0);
    struct proc_bsdinfo more;
    memset(&more, 0, sizeof(more));
    int n = proc_pidinfo(pid, PROC_PIDTBSDINFO, 0, &more, sizeof(more));
    printf("\n  proc_pidinfo: %d, 64-bit %d, traced %d, exiting %d, unknown %d\n", n == (int)sizeof(more), (more.pbi_flags & PROC_FLAG_LP64) != 0,
           (more.pbi_flags & PROC_FLAG_TRACED) != 0, (more.pbi_flags & PROC_FLAG_INEXIT) != 0, (more.pbi_flags & ~0x1fff) != 0);
}

int main(void)
{
    show("this program", getpid());
    show("its parent", getppid());
    fflush(stdout);
    int child = fork();
    if (!child) {
        /* a program opened from the Finder starts stopped today, and is continued */
        kill(getppid(), SIGSTOP);
        usleep(100000);
        kill(getppid(), SIGCONT);
        _exit(0);
    }
    waitpid(child, NULL, 0);
    show("continued", getpid());
    return 0;
}
