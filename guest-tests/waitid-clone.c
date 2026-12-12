/*
 * waitid and the process-style clone flags (guest fixture, musl; raw
 * syscall() for waitid and clone).
 *
 * Checks (the exit code is the check number, also printed on stderr with
 * errno; alarm(20) ends a hang with SIGALRM):
 *   10 setup failed (fork, pipe, signal)
 *   11 waitid(P_PID, WEXITED) on a child that _exit(7)s: signo SIGCHLD,
 *      code CLD_EXITED, pid, status 7, uid
 *   12 a child killed by SIGTERM: CLD_KILLED, status SIGTERM
 *   13 WEXITED|WNOWAIT leaves the child: kill(child, 0) works, then
 *      wait4 returns the same pid and status 7
 *   14 P_ALL|WEXITED|WNOHANG with a running child: 0, si_pid 0, si_signo 0
 *   15 P_PGID with id 0 and with the child's own group reap the child
 *   16 WSTOPPED: CLD_STOPPED / SIGSTOP; after SIGCONT, WCONTINUED:
 *      CLD_CONTINUED
 *   17 no WEXITED/WSTOPPED/WCONTINUED: EINVAL; P_PIDFD: EINVAL; no
 *      children: ECHILD
 *   18 the rusage argument is filled
 *   19 clone(CLONE_PARENT_SETTID|SIGCHLD): ptid is the child pid in the
 *      parent and getpid() in the child
 *   20 clone(CLONE_CHILD_SETTID|SIGCHLD): ctid is getpid() in the child
 *   21 clone(0): wait4(-1) reaps it; the parent's SIGCHLD handler ran
 *      (Linux would not signal: documented difference)
 *   22 clone(CLONE_FILES|SIGCHLD), clone(CLONE_NEWNS|SIGCHLD) and exit
 *      signal SIGUSR1: EINVAL
 *   24 waitid with a NULL siginfo succeeds
 *   25 clone(fn, stack, SIGCHLD, arg) runs fn on the new stack and the
 *      parent reaps its exit status
 *   23 __WALL and __WCLONE are accepted by waitid and wait4
 */
#define _GNU_SOURCE
#include <errno.h>
#include <sched.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

#define W_EXITED 4
#define W_STOPPED 2
#define W_CONTINUED 8
#define W_NOHANG 1
#define W_NOWAIT 0x01000000
#define W_ALL 0x40000000
#define W_CLONE 0x80000000u
#define CL_EXITED 1
#define CL_KILLED 2
#define CL_STOPPED 5
#define CL_CONTINUED 6

static void fail(int check, const char *what)
{
    fprintf(stderr, "waitid-clone check %d: %s (errno %d)\n", check, what,
        errno);
    _exit(check);
}

static long wid(int type, int id, unsigned *info, unsigned options,
    unsigned *usage)
{
    if (info != 0) memset(info, 0xa5, 128);
    return syscall(SYS_waitid, type, id, info, options, usage);
}

/* siginfo words: 0 signo, 2 code, 3 pid, 4 uid, 5 status */
static pid_t spawn_exit(int code)
{
    pid_t pid = fork();
    if (pid < 0) fail(10, "fork");
    if (pid == 0) _exit(code);
    return pid;
}

static pid_t spawn_pause(void)
{
    pid_t pid = fork();
    if (pid < 0) fail(10, "fork");
    if (pid == 0) { for (;;) pause(); }
    return pid;
}

static int clone_fn(void *argument) { return (int)(long)argument; }

static volatile int chld_seen;
static void on_chld(int number) { (void)number; chld_seen = 1; }

int main(void)
{
    unsigned info[32];
    unsigned usage[18];   /* the kernel layout: 32-bit timevals first */
    struct sigaction action;
    pid_t child, other;
    int status, pipefd[2], saved = 0;
    unsigned ptid = 0, ctid = 0;
    char byte;

    alarm(20);
    /* 11 */
    child = spawn_exit(7);
    if (wid(P_PID, child, info, W_EXITED, 0) != 0) fail(11, "waitid");
    if (info[0] != SIGCHLD || info[2] != CL_EXITED ||
            info[3] != (unsigned)child || info[5] != 7 ||
            info[4] != (unsigned)getuid()) {
        fprintf(stderr, "signo %u code %u pid %u uid %u status %u\n",
            info[0], info[2], info[3], info[4], info[5]);
        fail(11, "siginfo");
    }
    /* 12 */
    child = spawn_pause();
    kill(child, SIGTERM);
    if (wid(P_PID, child, info, W_EXITED, 0) != 0) fail(12, "waitid");
    if (info[0] != SIGCHLD || info[2] != CL_KILLED ||
            info[3] != (unsigned)child || info[5] != SIGTERM)
        fail(12, "siginfo");
    /* 13 */
    child = spawn_exit(7);
    if (wid(P_PID, child, info, W_EXITED | W_NOWAIT, 0) != 0)
        fail(13, "waitid WNOWAIT");
    if (info[3] != (unsigned)child) fail(13, "pid");
    if (kill(child, 0) != 0) fail(13, "kill(child, 0) after WNOWAIT");
    if (wait4(child, &status, 0, 0) != child || !WIFEXITED(status) ||
            WEXITSTATUS(status) != 7) fail(13, "wait4 after WNOWAIT");
    /* 14 */
    child = spawn_pause();
    if (wid(P_ALL, 0, info, W_EXITED | W_NOHANG, 0) != 0)
        fail(14, "waitid WNOHANG");
    if (info[3] != 0 || info[0] != 0) fail(14, "si_pid/si_signo not 0");
    kill(child, SIGKILL);
    if (waitpid(child, &status, 0) != child) fail(14, "reap");
    /* 15 */
    child = spawn_exit(3);
    if (wid(P_PGID, 0, info, W_EXITED, 0) != 0) fail(15, "waitid group 0");
    if (info[3] != (unsigned)child) fail(15, "group 0 pid");
    if (pipe(pipefd) != 0) fail(10, "pipe");
    child = fork();
    if (child < 0) fail(10, "fork");
    if (child == 0) {
        if (setpgid(0, 0) != 0) _exit(99);
        if (write(pipefd[1], "x", 1) != 1) _exit(98);
        _exit(3);
    }
    if (read(pipefd[0], &byte, 1) != 1) fail(10, "pipe read");
    if (wid(P_PGID, child, info, W_EXITED, 0) != 0) fail(15, "own group");
    if (info[3] != (unsigned)child) fail(15, "own group pid");
    close(pipefd[0]);
    close(pipefd[1]);
    /* 16 */
    child = fork();
    if (child < 0) fail(10, "fork");
    if (child == 0) { raise(SIGSTOP); for (;;) pause(); }
    if (wid(P_PID, child, info, W_STOPPED, 0) != 0) fail(16, "WSTOPPED");
    if (info[2] != CL_STOPPED || info[5] != SIGSTOP || info[3] != (unsigned)child)
        fail(16, "stopped siginfo");
    kill(child, SIGCONT);
    if (wid(P_PID, child, info, W_CONTINUED, 0) != 0) fail(16, "WCONTINUED");
    if (info[2] != CL_CONTINUED || info[3] != (unsigned)child)
        fail(16, "continued siginfo");
    kill(child, SIGKILL);
    if (wid(P_PID, child, info, W_EXITED, 0) != 0) fail(16, "reap");
    /* 17 */
    child = spawn_exit(0);
    errno = 0;
    if (wid(P_PID, child, info, 0, 0) != -1 || errno != EINVAL)
        fail(17, "no event options");
    errno = 0;
    if (wid(3, child, info, W_EXITED, 0) != -1 || errno != EINVAL)
        fail(17, "P_PIDFD");
    if (wid(P_PID, child, info, W_EXITED, 0) != 0) fail(17, "reap");
    errno = 0;
    if (wid(P_ALL, 0, info, W_EXITED, 0) != -1 || errno != ECHILD)
        fail(17, "no children");
    /* 18 */
    child = spawn_exit(0);
    memset(usage, 0xff, sizeof(usage));
    if (wid(P_PID, child, info, W_EXITED, usage) != 0) fail(18, "waitid");
    if (usage[0] > 100000 || usage[1] >= 1000000 || usage[2] > 100000 ||
            usage[3] >= 1000000)
        fail(18, "rusage not filled");
    /* 19 */
    ptid = 0;
    child = syscall(SYS_clone, CLONE_PARENT_SETTID | SIGCHLD, 0, &ptid, 0, 0);
    if (child < 0) fail(19, "clone");
    if (child == 0) _exit(ptid == (unsigned)getpid() ? 0 : 1);
    if (ptid != (unsigned)child) fail(19, "parent ptid");
    if (waitpid(child, &status, 0) != child || !WIFEXITED(status) ||
            WEXITSTATUS(status) != 0) fail(19, "child's ptid");
    /* 20 */
    ctid = 0;
    child = syscall(SYS_clone, CLONE_CHILD_SETTID | SIGCHLD, 0, 0, 0, &ctid);
    if (child < 0) fail(20, "clone");
    if (child == 0) _exit(ctid == (unsigned)getpid() ? 0 : 1);
    if (waitpid(child, &status, 0) != child || !WIFEXITED(status) ||
            WEXITSTATUS(status) != 0) fail(20, "child's ctid");
    /* 21 */
    memset(&action, 0, sizeof(action));
    action.sa_handler = on_chld;
    if (sigaction(SIGCHLD, &action, 0) != 0) fail(10, "sigaction");
    child = syscall(SYS_clone, 0, 0, 0, 0, 0);
    if (child < 0) fail(21, "clone(0)");
    if (child == 0) _exit(5);
    if (wait4(-1, &status, 0, 0) != child || !WIFEXITED(status) ||
            WEXITSTATUS(status) != 5) fail(21, "wait4(-1)");
    for (saved = 0; !chld_seen && saved < 200; ++saved) usleep(10000);
    if (!chld_seen) fail(21, "SIGCHLD handler did not run");
    action.sa_handler = SIG_DFL;
    sigaction(SIGCHLD, &action, 0);
    /* 22 */
    errno = 0;
    if (syscall(SYS_clone, CLONE_FILES | SIGCHLD, 0, 0, 0, 0) != -1 ||
            errno != EINVAL) fail(22, "CLONE_FILES");
    errno = 0;
    if (syscall(SYS_clone, 0x00020000 | SIGCHLD, 0, 0, 0, 0) != -1 ||
            errno != EINVAL) fail(22, "CLONE_NEWNS");
    errno = 0;
    if (syscall(SYS_clone, SIGUSR1, 0, 0, 0, 0) != -1 || errno != EINVAL)
        fail(22, "exit signal SIGUSR1");
    /* 23 */
    child = spawn_exit(2);
    if (wid(P_PID, child, info, W_EXITED | W_ALL | W_CLONE, 0) != 0)
        fail(23, "waitid __WALL|__WCLONE");
    other = spawn_exit(4);
    if (wait4(other, &status, W_ALL | W_CLONE, 0) != other ||
            WEXITSTATUS(status) != 4) fail(23, "wait4 __WALL|__WCLONE");
    /* 24 */
    child = spawn_exit(1);
    if (wid(P_PID, child, 0, W_EXITED, 0) != 0) fail(24, "NULL siginfo");
    /* 25 */
    {
        static char stack[16384] __attribute__((aligned(16)));
        child = clone(clone_fn, stack + sizeof(stack), SIGCHLD, (void *)9);
        if (child < 0) fail(25, "clone");
        if (waitpid(child, &status, 0) != child || !WIFEXITED(status) ||
                WEXITSTATUS(status) != 9) fail(25, "fn exit status");
    }
    return 0;
}
