// The child of a fork finds its bootstrap port and task in the library's variables.
#include <mach/mach.h>
#include <servers/bootstrap.h>
#include <stdio.h>
#include <sys/wait.h>
#include <unistd.h>

static void try(const char *who)
{
    mach_port_t port = MACH_PORT_NULL, right = MACH_PORT_NULL, asked = MACH_PORT_NULL;
    kern_return_t r = bootstrap_look_up(bootstrap_port, "com.apple.system.notification_center", &port);
    printf("%s: look up %d, found %d\n", who, r, port != MACH_PORT_NULL);
    printf("%s: new port %d\n", who, mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE, &right));
    r = task_get_bootstrap_port(mach_task_self(), &asked);
    printf("%s: asked %d, same %d\n", who, r, asked == bootstrap_port);
    fflush(stdout);
}

int main(void)
{
    try("parent");
    pid_t child = fork();
    if (!child) {
        try("child");
        pid_t next = fork();
        if (!next) {
            try("grandchild");
            _exit(5);
        }
        int status;
        waitpid(next, &status, 0);
        _exit(WEXITSTATUS(status) + 1);
    }
    int status;
    waitpid(child, &status, 0);
    printf("exit %d\n", WEXITSTATUS(status));
    try("parent again");
    return 0;
}
