/*
 * ITIMER_REAL and the parent-death signal across execve, and parent-death
 * delivery (guest fixture, musl).  Linux keeps an armed ITIMER_REAL and
 * the parent-death signal across execve and sends the parent-death signal
 * when the parent goes, even when it is killed with SIGKILL.  The fixture
 * re-execs itself with a mode in argv[1]; every check runs in a forked
 * child so the parent's own state stays clean.
 *
 * Checks (the exit code is the check number, also printed on stderr with
 * errno; alarm(20) ends a hang with SIGALRM):
 *   10 setup failed (fork, pipe, execve, sigaction)
 *   20 1 s after the fork, setitimer(ITIMER_REAL, 1.5 s) then execve:
 *      the new image's getitimer shows 0 < value <= 1.5 s, and SIGALRM
 *      arrives 1.0-2.0 s after the original arm (an early one means the
 *      core counted the time before the arm too)
 *   21 PR_SET_PDEATHSIG(SIGUSR1) then execve: PR_GET_PDEATHSIG reads
 *      SIGUSR1
 *   22 A -> B -> C; C sets PR_SET_PDEATHSIG(SIGUSR1); B kills itself with
 *      SIGKILL: C's handler writes a byte A sees within 1000 ms
 *   23 the same, B calls _exit(0): byte within 1000 ms, and C's getppid()
 *      is 1 by then
 *   24 after PR_SET_PDEATHSIG, /proc/self/task lists as many entries as
 *      before; a child forked after it reads PR_GET_PDEATHSIG 0 and gets
 *      no SIGUSR1 when its parent exits (500 ms)
 *   25 an armed process calling _exit(0) is reaped within 500 ms
 *   26 as root: PR_SET_PDEATHSIG(SIGUSR1), setresuid(1000, 1000, 1000):
 *      PR_GET_PDEATHSIG reads 0 (skipped when not root)
 *   27 PR_SET_PDEATHSIG set after the parent already died (getppid() 1):
 *      no signal within 500 ms
 *   28 as 22, but C execs itself after PR_SET_PDEATHSIG(SIGUSR1): the new
 *      image's handler writes a byte A sees within 1000 ms of B's SIGKILL
 *   29 C sets PR_SET_PDEATHSIG(SIGUSR1) then 0, its parent exits, and C
 *      sets SIGUSR1 again (getppid() 1 by then): no signal within 300 ms
 */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static const char *self_path;
static int signal_pipe = -1;
static volatile sig_atomic_t got_signal;

static void fail(int check, const char *what)
{
    fprintf(stderr, "exec-lifetimes check %d: %s (errno %d)\n", check, what,
        errno);
    _exit(check);
}

static long long now_ns(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (long long)t.tv_sec * 1000000000LL + t.tv_nsec;
}

static void on_signal(int signal_number)
{
    char byte = 'd';
    (void)signal_number;
    got_signal = 1;
    if (signal_pipe >= 0) (void)write(signal_pipe, &byte, 1);
}

static void catch_signal(int check, int signal_number)
{
    struct sigaction action;
    memset(&action, 0, sizeof(action));
    action.sa_handler = on_signal;
    sigemptyset(&action.sa_mask);
    if (sigaction(signal_number, &action, 0) != 0) fail(check, "sigaction");
}

static int pdeathsig(void)
{
    int value = -1;
    if (prctl(PR_GET_PDEATHSIG, &value, 0, 0, 0) != 0) return -1;
    return value;
}

static void wait_signal(void)
{
    sigset_t empty;
    sigemptyset(&empty);
    while (!got_signal) sigsuspend(&empty);
}

/* Sleeps ms milliseconds, a handler run or not. */
static void sleep_ms(long ms)
{
    long long end = now_ns() + ms * 1000000LL;
    long long left;
    while ((left = end - now_ns()) > 0) {
        struct timespec t;
        t.tv_sec = (time_t)(left / 1000000000LL);
        t.tv_nsec = (long)(left % 1000000000LL);
        nanosleep(&t, 0);
    }
}

/* Waits up to ms milliseconds for one byte; 0 when none came. */
static char read_byte(int descriptor, int ms)
{
    struct pollfd entry;
    char byte;
    entry.fd = descriptor;
    entry.events = POLLIN;
    entry.revents = 0;
    if (poll(&entry, 1, ms) != 1) return 0;
    if (read(descriptor, &byte, 1) != 1) return 0;
    return byte;
}

/* Runs body in a forked child and returns its failure code, or 0. */
static int run_check(void (*body)(void))
{
    int status;
    pid_t pid = fork();
    if (pid < 0) fail(10, "fork");
    if (pid == 0) {
        alarm(20);
        body();
        _exit(0);
    }
    if (waitpid(pid, &status, 0) != pid) fail(10, "waitpid");
    if (WIFEXITED(status)) return WEXITSTATUS(status);
    fprintf(stderr, "exec-lifetimes: check child killed by signal %d\n",
        WTERMSIG(status));
    return 10;
}

/* ---- 20: ITIMER_REAL across execve ---- */

static void itimer_exec(void)
{
    struct itimerval value;
    char armed[32];
    char *arguments[4];
    /* Away from the fork, so that a start time counted from the fork
       rather than the execve shows up as an early SIGALRM. */
    sleep_ms(1000);
    memset(&value, 0, sizeof(value));
    value.it_value.tv_sec = 1;
    value.it_value.tv_usec = 500000;
    snprintf(armed, sizeof(armed), "%lld", now_ns());
    if (setitimer(ITIMER_REAL, &value, 0) != 0) fail(20, "setitimer");
    arguments[0] = (char *)self_path;
    arguments[1] = "itimer-child";
    arguments[2] = armed;
    arguments[3] = 0;
    execv(self_path, arguments);
    fail(10, "execv");
}

static int itimer_child(const char *armed_text)
{
    struct itimerval value;
    long long armed = atoll(armed_text), elapsed;
    long long left;
    if (getitimer(ITIMER_REAL, &value) != 0) fail(20, "getitimer");
    left = (long long)value.it_value.tv_sec * 1000000LL +
        value.it_value.tv_usec;
    if (left <= 0 || left > 1500000LL) {
        fprintf(stderr, "exec-lifetimes: carried timer %lld us\n", left);
        errno = 0;
        fail(20, "getitimer after execve");
    }
    catch_signal(10, SIGALRM);
    wait_signal();
    elapsed = (now_ns() - armed) / 1000000LL;
    if (elapsed < 1000 || elapsed > 2000) {
        fprintf(stderr, "exec-lifetimes: SIGALRM after %lld ms\n", elapsed);
        errno = 0;
        fail(20, "SIGALRM time");
    }
    return 0;
}

/* ---- 21: PR_SET_PDEATHSIG across execve ---- */

static void pdeath_exec(void)
{
    char *arguments[3];
    if (prctl(PR_SET_PDEATHSIG, SIGUSR1, 0, 0, 0) != 0)
        fail(21, "PR_SET_PDEATHSIG");
    arguments[0] = (char *)self_path;
    arguments[1] = "pdeath-get";
    arguments[2] = 0;
    execv(self_path, arguments);
    fail(10, "execv");
}

static int pdeath_get(void)
{
    int value = pdeathsig();
    if (value != SIGUSR1) {
        fprintf(stderr, "exec-lifetimes: PR_GET_PDEATHSIG %d\n", value);
        fail(21, "PR_GET_PDEATHSIG after execve");
    }
    return 0;
}

/* ---- 22, 23, 28: delivery when the parent goes ---- */

/* C's side once armed: the handler, the ready byte, then the wait. */
static void orphan_wait(int check, int data, int ready)
{
    char byte;
    signal_pipe = data;
    catch_signal(10, SIGUSR1);
    if (pdeathsig() != SIGUSR1) {
        errno = 0;
        fail(check, "PR_GET_PDEATHSIG is not SIGUSR1");
    }
    if (write(ready, "r", 1) != 1) fail(10, "write ready");
    wait_signal();
    byte = getppid() == 1 ? 'p' : 'q';
    (void)write(data, &byte, 1);
    _exit(0);
}

/* 28: the image C execs into (argv: mode, data fd, ready fd). */
static int pdeath_exec_wait(const char *data_text, const char *ready_text)
{
    alarm(10);  /* not left behind if no signal comes */
    orphan_wait(28, atoi(data_text), atoi(ready_text));
    return 0;
}

/* A (the caller) -> B -> C.  C arms SIGUSR1 (and, with exec_child, execs
   itself) and tells B; B then dies (SIGKILL or _exit); A reaps B and
   waits for C's handler byte. */
static void orphan_delivery(int check, int kill_parent, int exec_child)
{
    int data[2], ready[2], status;
    pid_t b;
    char byte;
    if (pipe(data) != 0 || pipe(ready) != 0) fail(10, "pipe");
    b = fork();
    if (b < 0) fail(10, "fork");
    if (b == 0) {
        pid_t c;
        close(data[0]);
        c = fork();
        if (c < 0) _exit(10);
        if (c == 0) {
            close(ready[0]);
            if (exec_child) {
                char data_text[16], ready_text[16];
                char *arguments[5];
                if (prctl(PR_SET_PDEATHSIG, SIGUSR1, 0, 0, 0) != 0)
                    fail(check, "PR_SET_PDEATHSIG");
                snprintf(data_text, sizeof(data_text), "%d", data[1]);
                snprintf(ready_text, sizeof(ready_text), "%d", ready[1]);
                arguments[0] = (char *)self_path;
                arguments[1] = "pdeath-exec-wait";
                arguments[2] = data_text;
                arguments[3] = ready_text;
                arguments[4] = 0;
                execv(self_path, arguments);
                fail(10, "execv");
            }
            alarm(10);  /* not left behind if no signal comes */
            if (prctl(PR_SET_PDEATHSIG, SIGUSR1, 0, 0, 0) != 0)
                fail(check, "PR_SET_PDEATHSIG");
            orphan_wait(check, data[1], ready[1]);
        }
        close(data[1]);
        close(ready[1]);
        if (read(ready[0], &byte, 1) != 1) _exit(10);
        if (kill_parent) kill(getpid(), SIGKILL);
        _exit(0);
    }
    close(data[1]);
    close(ready[0]);
    close(ready[1]);
    if (waitpid(b, &status, 0) != b) fail(10, "waitpid B");
    if (kill_parent ? !WIFSIGNALED(status) || WTERMSIG(status) != SIGKILL :
            !WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        errno = 0;
        fail(10, "B did not end as planned");
    }
    if (read_byte(data[0], 1000) != 'd') {
        errno = 0;
        fail(check, "no parent-death signal within 1000 ms");
    }
    byte = read_byte(data[0], 1000);
    if (!kill_parent && byte != 'p') {
        errno = 0;
        fail(check, "getppid() is not 1 after the parent exited");
    }
}

static void delivery_killed(void) { orphan_delivery(22, 1, 0); }
static void delivery_exited(void) { orphan_delivery(23, 0, 0); }
static void delivery_after_exec(void) { orphan_delivery(28, 1, 1); }

/* ---- 24: the watcher is invisible and not inherited ---- */

static int task_count(void)
{
    DIR *directory = opendir("/proc/self/task");
    struct dirent *entry;
    int count = 0;
    if (directory == 0) fail(24, "opendir /proc/self/task");
    while ((entry = readdir(directory)) != 0)
        if (entry->d_name[0] != '.') count++;
    closedir(directory);
    return count;
}

static void watcher_hidden(void)
{
    int data[2], before, after;
    pid_t p;
    char byte;
    if (pipe(data) != 0) fail(10, "pipe");
    p = fork();
    if (p < 0) fail(10, "fork");
    if (p == 0) {
        pid_t q;
        close(data[0]);
        before = task_count();
        if (prctl(PR_SET_PDEATHSIG, SIGUSR1, 0, 0, 0) != 0)
            fail(24, "PR_SET_PDEATHSIG");
        /* Let a started watcher get going (and named) first. */
        sleep_ms(50);
        after = task_count();
        if (after != before) {
            fprintf(stderr, "exec-lifetimes: tasks %d -> %d\n", before,
                after);
            errno = 0;
            fail(24, "/proc/self/task count changed");
        }
        q = fork();
        if (q < 0) _exit(10);
        if (q == 0) {
            catch_signal(10, SIGUSR1);
            byte = pdeathsig() == 0 ? 'z' : 'n';
            (void)write(data[1], &byte, 1);
            /* The parent exits now; stay 500 ms and report. */
            sleep_ms(500);
            byte = got_signal ? 's' : 'k';
            (void)write(data[1], &byte, 1);
            _exit(0);
        }
        _exit(0);
    }
    close(data[1]);
    byte = read_byte(data[0], 5000);
    if (byte == 0) fail(24, "no report from the watcher check");
    if (byte != 'z') {
        errno = 0;
        fail(24, "fork child reads a parent-death signal");
    }
    (void)waitpid(p, 0, 0);
    byte = read_byte(data[0], 5000);
    if (byte != 'k') {
        errno = 0;
        fail(24, byte == 's' ? "fork child got SIGUSR1" :
            "no report from the fork child");
    }
}

/* ---- 25: an armed process exits promptly ---- */

static void armed_exit(void)
{
    long long start;
    int status;
    pid_t p = fork();
    if (p < 0) fail(10, "fork");
    if (p == 0) {
        if (prctl(PR_SET_PDEATHSIG, SIGUSR1, 0, 0, 0) != 0) _exit(25);
        _exit(0);
    }
    start = now_ns();
    for (;;) {
        pid_t done = waitpid(p, &status, WNOHANG);
        if (done == p) break;
        if (done < 0) fail(10, "waitpid");
        if (now_ns() - start > 500000000LL) {
            errno = 0;
            kill(p, SIGKILL);
            fail(25, "armed process not reaped within 500 ms");
        }
        sleep_ms(10);
    }
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        errno = 0;
        fail(25, "armed process status");
    }
}

/* ---- 26: a credential change clears it ---- */

static void credential_clear(void)
{
    if (getuid() != 0) {
        fprintf(stderr, "exec-lifetimes: not root, check 26 skipped\n");
        return;
    }
    if (prctl(PR_SET_PDEATHSIG, SIGUSR1, 0, 0, 0) != 0)
        fail(26, "PR_SET_PDEATHSIG");
    if (setresuid(1000, 1000, 1000) != 0) fail(26, "setresuid");
    if (pdeathsig() != 0) {
        errno = 0;
        fail(26, "PR_GET_PDEATHSIG not 0 after setresuid");
    }
}

/* ---- 27: the parent already gone at prctl time ---- */

static void parent_gone(void)
{
    int data[2];
    pid_t p;
    char byte;
    if (pipe(data) != 0) fail(10, "pipe");
    p = fork();
    if (p < 0) fail(10, "fork");
    if (p == 0) {
        pid_t c;
        close(data[0]);
        c = fork();
        if (c < 0) _exit(10);
        if (c == 0) {
            long long start = now_ns();
            while (getppid() != 1) {
                if (now_ns() - start > 5000000000LL) _exit(10);
                sleep_ms(10);
            }
            catch_signal(10, SIGUSR1);
            if (prctl(PR_SET_PDEATHSIG, SIGUSR1, 0, 0, 0) != 0) _exit(27);
            sleep_ms(500);
            byte = got_signal ? 's' : 'k';
            (void)write(data[1], &byte, 1);
            _exit(0);
        }
        _exit(0);
    }
    close(data[1]);
    (void)waitpid(p, 0, 0);
    byte = read_byte(data[0], 8000);
    if (byte != 'k') {
        errno = 0;
        fail(27, byte == 's' ? "signal sent for a parent already gone" :
            "no report from the orphan");
    }
}

/* ---- 29: re-armed after a disarmed parent death ---- */

static void rearm_orphan(void)
{
    int data[2], ready[2];
    pid_t p;
    char byte;
    if (pipe(data) != 0 || pipe(ready) != 0) fail(10, "pipe");
    p = fork();
    if (p < 0) fail(10, "fork");
    if (p == 0) {
        pid_t c;
        close(data[0]);
        close(ready[1]);
        c = fork();
        if (c < 0) _exit(10);
        if (c == 0) {
            long long start;
            close(ready[0]);
            if (prctl(PR_SET_PDEATHSIG, SIGUSR1, 0, 0, 0) != 0) _exit(29);
            if (prctl(PR_SET_PDEATHSIG, 0, 0, 0, 0) != 0) _exit(29);
            byte = 'r';
            (void)write(data[1], &byte, 1);
            start = now_ns();
            while (getppid() != 1) {
                if (now_ns() - start > 5000000000LL) _exit(10);
                sleep_ms(10);
            }
            catch_signal(10, SIGUSR1);
            if (prctl(PR_SET_PDEATHSIG, SIGUSR1, 0, 0, 0) != 0) _exit(29);
            sleep_ms(300);
            byte = got_signal ? 's' : 'k';
            (void)write(data[1], &byte, 1);
            _exit(0);
        }
        /* Exits once C is armed and disarmed again. */
        (void)read(ready[0], &byte, 1);
        _exit(0);
    }
    close(data[1]);
    close(ready[0]);
    if (read_byte(data[0], 5000) != 'r') {
        errno = 0;
        fail(29, "no ready byte from the orphan");
    }
    close(ready[1]);
    (void)waitpid(p, 0, 0);
    byte = read_byte(data[0], 8000);
    if (byte != 'k') {
        errno = 0;
        fail(29, byte == 's' ? "re-armed signal sent for the dead parent" :
            "no report from the orphan");
    }
}

int main(int argc, char **argv)
{
    static void (*const checks[])(void) = { itimer_exec, pdeath_exec,
        delivery_killed, delivery_exited, watcher_hidden, armed_exit,
        credential_clear, parent_gone, delivery_after_exec, rearm_orphan };
    unsigned i;
    self_path = argv[0];
    if (argc > 2 && strcmp(argv[1], "itimer-child") == 0)
        return itimer_child(argv[2]);
    alarm(20);
    if (argc > 1 && strcmp(argv[1], "pdeath-get") == 0) return pdeath_get();
    if (argc > 3 && strcmp(argv[1], "pdeath-exec-wait") == 0)
        return pdeath_exec_wait(argv[2], argv[3]);
    for (i = 0; i != sizeof(checks) / sizeof(checks[0]); ++i) {
        int code = run_check(checks[i]);
        if (code != 0) return code;
    }
    return 0;
}
