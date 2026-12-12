/*
 * pause, rt_sigpending, rt_sigtimedwait and Linux's restart rules for
 * waits that a signal without a handler reaches (guest fixture, musl; raw
 * syscall() for the calls under test).
 *
 * Checks (the exit code is the check number, also printed on stderr with
 * errno; alarm(20) ends a hang with SIGALRM):
 *   10 setup failed (fork, pipe, sigaction, epoll)
 *   30 pause() returns EINTR after a SIGUSR1 handler ran (sent by a child
 *      after 200 ms)
 *   31 rt_sigpending: SIGUSR1 (raise) and SIGUSR2 (kill) blocked and sent
 *      are both in the set; an unblocked ignored SIGWINCH is not; size 16
 *      is EINVAL and size 4 writes 4 bytes (Linux takes any size up to 8)
 *   32 rt_sigtimedwait with 200 ms and nothing sent: EAGAIN after
 *      150-400 ms; a zero timeout: EAGAIN at once
 *   33 a blocked SIGUSR1 sent by another process before the call comes
 *      back at once with si_signo SIGUSR1 and si_pid the sender; it is
 *      then no longer pending; the same for SIGUSR2 while a signalfd
 *      wants it (the process queue)
 *   34 a blocked SIGUSR2 sent 200 ms after the call starts is returned;
 *      an unblocked SIGINT with a handler ends the wait with EINTR
 *   35 rt_sigtimedwait_time64 (421) with a 64-bit timespec: zero and
 *      200 ms timeouts give EAGAIN, a pending SIGUSR1 is returned
 *   36 a child in sigsuspend(empty) with a SIGUSR1 handler is stopped by
 *      SIGTSTP (default) and continued; its sigsuspend returns EINTR only
 *      after SIGUSR1, and the handler saw SIGUSR1
 *   37 nanosleep(1 s) with SIGWINCH (default: ignore) sent at 300 ms
 *      returns 0 after 0.95-1.3 s
 *   38 read on an empty pipe: a SIGCHLD (default) arrives, the read stays
 *      blocked and returns the byte written at 500 ms
 *   39 poll(pipe, 1000 ms), ppoll(1 s) and nanosleep(1 s) in a child
 *      stopped (SIGSTOP) at 200 ms and continued at 400 ms return 0 after
 *      0.95-1.4 s
 *   40 epoll_wait(3 s) in a child stopped and continued returns 0 at its
 *      timeout: QNX doesn't interrupt a wait at a stop or a SIGCONT
 *      (measured natively for poll, nanosleep and sigtimedwait), so the
 *      EINTR Linux gives here (signal(7)) is a documented difference
 *   41 a SIGUSR1 handler without SA_RESTART makes read return EINTR; with
 *      SA_RESTART the read goes on and returns the byte written later
 *   42 a SIGTSTP (default) queued by signalfd's collector and let in by
 *      ppoll's mask stops the child; after SIGCONT (500 ms later) the
 *      ppoll(1 s) goes on with the time it had left and returns 0 after
 *      0.95-1.4 s
 */
#define _GNU_SOURCE
#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/epoll.h>
#include <sys/signalfd.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define NR_PAUSE 29
#define NR_NANOSLEEP 162
#define NR_POLL 168
#define NR_RT_SIGPENDING 176
#define NR_RT_SIGTIMEDWAIT 177
#define NR_RT_SIGSUSPEND 179
#define NR_EPOLL_WAIT 252
#define NR_PPOLL 336
#define NR_RT_SIGTIMEDWAIT_TIME64 421

static volatile sig_atomic_t handled;

static void fail(int check, const char *what)
{
    fprintf(stderr, "signal-waits check %d: %s (errno %d)\n", check, what,
        errno);
    _exit(check);
}

static void on_signal(int number)
{
    handled = number;
}

static long long now_ms(void)
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (long long)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

static void sleep_ms(int milliseconds)
{
    struct timespec t = { milliseconds / 1000,
        (long)(milliseconds % 1000) * 1000000L };
    while (nanosleep(&t, &t) != 0 && errno == EINTR) {}
}

static void set_handler(int number, void (*handler)(int), int flags)
{
    struct sigaction action;
    memset(&action, 0, sizeof(action));
    action.sa_handler = handler;
    action.sa_flags = flags;
    sigemptyset(&action.sa_mask);
    if (sigaction(number, &action, 0) != 0) fail(10, "sigaction");
}

static void block(int number, int how)
{
    sigset_t set;
    sigemptyset(&set);
    sigaddset(&set, number);
    if (sigprocmask(how, &set, 0) != 0) fail(10, "sigprocmask");
}

/* A child that sends number to the parent after delay ms. */
static pid_t send_later(int number, int delay)
{
    pid_t parent = getpid(), pid = fork();
    if (pid < 0) fail(10, "fork");
    if (pid == 0) {
        sleep_ms(delay);
        kill(parent, number);
        _exit(0);
    }
    return pid;
}

static void reap(pid_t pid)
{
    int status;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
}

static uint32_t mask_of(int number)
{
    return 1u << (number - 1);
}

static uint32_t pending_word(void)
{
    uint32_t words[2] = { 0, 0 };
    if (syscall(NR_RT_SIGPENDING, words, 8) != 0)
        fail(31, "rt_sigpending");
    return words[0];
}

static long timed_wait(int number, unsigned *info, long milliseconds)
{
    uint32_t set[2] = { mask_of(number), 0 };
    int32_t timeout[2] = { (int32_t)(milliseconds / 1000),
        (int32_t)(milliseconds % 1000) * 1000000 };
    if (info != 0) memset(info, 0, 128);
    return syscall(NR_RT_SIGTIMEDWAIT, set, info, timeout, 8);
}

static long timed_wait64(int number, unsigned *info, long milliseconds)
{
    uint32_t set[2] = { mask_of(number), 0 };
    int64_t timeout[2] = { milliseconds / 1000,
        (milliseconds % 1000) * 1000000 };
    if (info != 0) memset(info, 0, 128);
    return syscall(NR_RT_SIGTIMEDWAIT_TIME64, set, info, timeout, 8);
}

/* Waits until number is pending (sent by another process), up to 5 s. */
static void await_pending(int check, int number)
{
    long long end = now_ms() + 5000;
    while ((pending_word() & mask_of(number)) == 0)
        if (now_ms() > end) fail(check, "signal never pending");
        else sleep_ms(10);
}

static void check_pause(void)
{
    pid_t child;
    long result;
    handled = 0;
    set_handler(SIGUSR1, on_signal, 0);
    child = send_later(SIGUSR1, 200);
    errno = 0;
    result = syscall(NR_PAUSE);
    if (result != -1 || errno != EINTR) fail(30, "pause did not end EINTR");
    if (handled != SIGUSR1) fail(30, "handler did not run");
    reap(child);
    set_handler(SIGUSR1, SIG_DFL, 0);
}

static void check_pending(void)
{
    uint32_t words[4];
    uint32_t pending;
    block(SIGUSR1, SIG_BLOCK);
    block(SIGUSR2, SIG_BLOCK);
    set_handler(SIGWINCH, SIG_IGN, 0);
    raise(SIGUSR1);
    kill(getpid(), SIGUSR2);
    raise(SIGWINCH);
    pending = pending_word();
    if ((pending & mask_of(SIGUSR1)) == 0) fail(31, "SIGUSR1 not pending");
    if ((pending & mask_of(SIGUSR2)) == 0) fail(31, "SIGUSR2 not pending");
    if ((pending & mask_of(SIGWINCH)) != 0) fail(31, "SIGWINCH pending");
    errno = 0;
    if (syscall(NR_RT_SIGPENDING, words, 16) != -1 || errno != EINVAL)
        fail(31, "size 16 not EINVAL");
    words[0] = 0; words[1] = 0xa5a5a5a5u;
    if (syscall(NR_RT_SIGPENDING, words, 4) != 0)
        fail(31, "size 4 failed");
    if ((words[0] & mask_of(SIGUSR1)) == 0 || words[1] != 0xa5a5a5a5u)
        fail(31, "size 4 wrote the wrong bytes");
    set_handler(SIGWINCH, SIG_DFL, 0);
    /* Taken by rt_sigtimedwait (not pending afterwards). */
    if (timed_wait(SIGUSR1, 0, 0) != SIGUSR1) fail(31, "take SIGUSR1");
    if (timed_wait(SIGUSR2, 0, 0) != SIGUSR2) fail(31, "take SIGUSR2");
    if ((pending_word() & (mask_of(SIGUSR1) | mask_of(SIGUSR2))) != 0)
        fail(31, "still pending after rt_sigtimedwait");
}

static void check_timeouts(void)
{
    long long start = now_ms(), elapsed;
    long result;
    errno = 0;
    result = timed_wait(SIGUSR1, 0, 200);
    elapsed = now_ms() - start;
    if (result != -1 || errno != EAGAIN) fail(32, "200 ms not EAGAIN");
    if (elapsed < 150 || elapsed > 400) {
        fprintf(stderr, "signal-waits: 200 ms wait took %lld ms\n", elapsed);
        fail(32, "200 ms wait timing");
    }
    start = now_ms();
    errno = 0;
    result = timed_wait(SIGUSR1, 0, 0);
    if (result != -1 || errno != EAGAIN) fail(32, "zero timeout not EAGAIN");
    if (now_ms() - start > 100) fail(32, "zero timeout waited");
}

/* A child that sends number to the parent, then waits to be killed. */
static pid_t send_and_stay(int number)
{
    pid_t parent = getpid(), pid = fork();
    if (pid < 0) fail(10, "fork");
    if (pid == 0) {
        kill(parent, number);
        for (;;) pause();
    }
    return pid;
}

static void take_sent(int number)
{
    unsigned info[32];
    long long start;
    pid_t child = send_and_stay(number);
    await_pending(33, number);
    start = now_ms();
    if (timed_wait(number, info, 2000) != number) fail(33, "not returned");
    if (now_ms() - start > 300) fail(33, "not returned at once");
    if ((int)info[0] != number) fail(33, "si_signo");
    if ((pid_t)info[3] != child) {
        fprintf(stderr, "signal-waits: si_pid %d, sender %d\n",
            (int)info[3], (int)child);
        fail(33, "si_pid is not the sender");
    }
    if ((pending_word() & mask_of(number)) != 0) fail(33, "still pending");
    kill(child, SIGKILL);
    reap(child);
}

static void check_sent_before(void)
{
    sigset_t only;
    int fd;
    take_sent(SIGUSR1);
    /* With a signalfd wanting SIGUSR2, the collector may take it into
       the process queue. */
    sigemptyset(&only);
    sigaddset(&only, SIGUSR2);
    fd = signalfd(-1, &only, SFD_CLOEXEC);
    if (fd < 0) fail(10, "signalfd");
    take_sent(SIGUSR2);
    close(fd);
}

static void check_sent_during(void)
{
    long long start = now_ms(), elapsed;
    pid_t child = send_later(SIGUSR2, 200);
    long result = timed_wait(SIGUSR2, 0, 3000);
    elapsed = now_ms() - start;
    if (result != SIGUSR2) fail(34, "SIGUSR2 not returned");
    if (elapsed < 100 || elapsed > 2000) fail(34, "SIGUSR2 timing");
    reap(child);
    handled = 0;
    set_handler(SIGINT, on_signal, 0);
    child = send_later(SIGINT, 200);
    errno = 0;
    result = timed_wait(SIGUSR2, 0, 3000);
    if (result != -1 || errno != EINTR) fail(34, "SIGINT did not end EINTR");
    if (handled != SIGINT) fail(34, "SIGINT handler did not run");
    reap(child);
    set_handler(SIGINT, SIG_DFL, 0);
}

static void check_time64(void)
{
    long long start = now_ms(), elapsed;
    long result;
    unsigned info[32];
    errno = 0;
    if (timed_wait64(SIGUSR1, 0, 0) != -1 || errno != EAGAIN)
        fail(35, "zero timeout not EAGAIN");
    start = now_ms();
    errno = 0;
    result = timed_wait64(SIGUSR1, 0, 200);
    elapsed = now_ms() - start;
    if (result != -1 || errno != EAGAIN) fail(35, "200 ms not EAGAIN");
    if (elapsed < 150 || elapsed > 400) fail(35, "200 ms timing");
    raise(SIGUSR1);
    if (timed_wait64(SIGUSR1, info, 1000) != SIGUSR1 ||
            (int)info[0] != SIGUSR1)
        fail(35, "pending SIGUSR1 not returned");
}

/* Child of check 36: reports on the pipe which signal ended sigsuspend. */
static void suspend_child(int write_fd)
{
    uint32_t empty[2] = { 0, 0 };
    unsigned char report;
    long result;
    handled = 0;
    setpgid(0, 0);
    set_handler(SIGUSR1, on_signal, 0);
    errno = 0;
    result = syscall(NR_RT_SIGSUSPEND, empty, 8);
    report = (unsigned char)handled;
    if (result != -1 || errno != EINTR) report = 0xff;
    if (write(write_fd, &report, 1) != 1) _exit(2);
    _exit(0);
}

static int readable_now(int fd)
{
    struct pollfd entry = { fd, POLLIN, 0 };
    return poll(&entry, 1, 0) > 0;
}

static void check_stop_in_suspend(void)
{
    int fds[2], status;
    unsigned char report = 0;
    pid_t child;
    if (pipe(fds) != 0) fail(10, "pipe");
    child = fork();
    if (child < 0) fail(10, "fork");
    if (child == 0) {
        close(fds[0]);
        suspend_child(fds[1]);
    }
    close(fds[1]);
    sleep_ms(300);
    kill(child, SIGTSTP);
    if (waitpid(child, &status, WUNTRACED) != child || !WIFSTOPPED(status) ||
            WSTOPSIG(status) != SIGTSTP)
        fail(36, "child not stopped by SIGTSTP");
    if (readable_now(fds[0])) fail(36, "sigsuspend ended at the stop");
    kill(child, SIGCONT);
    sleep_ms(300);
    if (readable_now(fds[0])) fail(36, "sigsuspend ended at SIGCONT");
    kill(child, SIGUSR1);
    if (read(fds[0], &report, 1) != 1) fail(36, "no report");
    if (report != SIGUSR1) {
        fprintf(stderr, "signal-waits: sigsuspend report %d\n", report);
        fail(36, "sigsuspend not ended by SIGUSR1");
    }
    reap(child);
    close(fds[0]);
}

static void check_ignored_in_sleep(void)
{
    int32_t request[2] = { 1, 0 };
    long long start = now_ms(), elapsed;
    pid_t child = send_later(SIGWINCH, 300);
    long result = syscall(NR_NANOSLEEP, request, 0);
    elapsed = now_ms() - start;
    if (result != 0) fail(37, "nanosleep did not return 0");
    if (elapsed < 950 || elapsed > 1300) {
        fprintf(stderr, "signal-waits: nanosleep took %lld ms\n", elapsed);
        fail(37, "nanosleep timing");
    }
    reap(child);
}

static void check_sigchld_in_read(void)
{
    int fds[2];
    char byte = 0;
    long long start;
    pid_t quick, writer;
    if (pipe(fds) != 0) fail(10, "pipe");
    start = now_ms();
    quick = fork();
    if (quick < 0) fail(10, "fork");
    if (quick == 0) { sleep_ms(200); _exit(0); }
    writer = fork();
    if (writer < 0) fail(10, "fork");
    if (writer == 0) {
        sleep_ms(500);
        if (write(fds[1], "x", 1) != 1) _exit(1);
        _exit(0);
    }
    errno = 0;
    if (syscall(SYS_read, fds[0], &byte, 1) != 1 || byte != 'x')
        fail(38, "read did not return the byte");
    if (now_ms() - start < 400) fail(38, "read returned early");
    reap(quick);
    reap(writer);
    close(fds[0]);
    close(fds[1]);
}

/* Runs wait_check in a child stopped at 200 ms and continued at 400 ms;
   the child's exit status is the check's result. */
static void stopped_child(int check, int (*wait_check)(int))
{
    int status;
    pid_t child = fork();
    if (child < 0) fail(10, "fork");
    if (child == 0) _exit(wait_check(check));
    sleep_ms(200);
    kill(child, SIGSTOP);
    sleep_ms(200);
    kill(child, SIGCONT);
    if (waitpid(child, &status, 0) != child) fail(10, "waitpid");
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        fprintf(stderr, "signal-waits: child status %#x\n", status);
        fail(check, "child's wait did not behave as Linux");
    }
}

static int timed_ok(const char *name, long long start)
{
    long long elapsed = now_ms() - start;
    if (elapsed >= 950 && elapsed <= 1400) return 1;
    fprintf(stderr, "signal-waits: %s took %lld ms\n", name, elapsed);
    return 0;
}

static int poll_through_stop(int check)
{
    int fds[2];
    struct pollfd entry;
    long long start;
    long result;
    if (pipe(fds) != 0) return 10;
    entry.fd = fds[0];
    entry.events = POLLIN;
    entry.revents = 0;
    start = now_ms();
    result = syscall(NR_POLL, &entry, 1, 1000);
    if (result != 0 || !timed_ok("poll", start)) {
        fprintf(stderr, "signal-waits: poll %ld errno %d\n", result, errno);
        return check;
    }
    return 0;
}

static int ppoll_through_stop(int check)
{
    int fds[2];
    struct pollfd entry;
    int32_t timeout[2] = { 1, 0 };
    long long start;
    long result;
    if (pipe(fds) != 0) return 10;
    entry.fd = fds[0];
    entry.events = POLLIN;
    entry.revents = 0;
    start = now_ms();
    result = syscall(NR_PPOLL, &entry, 1, timeout, 0, 8);
    if (result != 0 || !timed_ok("ppoll", start)) {
        fprintf(stderr, "signal-waits: ppoll %ld errno %d\n", result, errno);
        return check;
    }
    return 0;
}

static int sleep_through_stop(int check)
{
    int32_t request[2] = { 1, 0 };
    long long start = now_ms();
    long result = syscall(NR_NANOSLEEP, request, 0);
    if (result != 0 || !timed_ok("nanosleep", start)) {
        fprintf(stderr, "signal-waits: nanosleep %ld errno %d\n", result,
            errno);
        return check;
    }
    return 0;
}

static int epoll_through_stop(int check)
{
    int fds[2], epoll_fd;
    struct epoll_event event, ready;
    long result;
    if (pipe(fds) != 0) return 10;
    epoll_fd = epoll_create1(0);
    if (epoll_fd < 0) return 10;
    memset(&event, 0, sizeof(event));
    event.events = EPOLLIN;
    event.data.fd = fds[0];
    if (epoll_ctl(epoll_fd, EPOLL_CTL_ADD, fds[0], &event) != 0) return 10;
    errno = 0;
    result = syscall(NR_EPOLL_WAIT, epoll_fd, &ready, 1, 3000);
    if (result != 0) {
        fprintf(stderr, "signal-waits: epoll_wait %ld errno %d\n", result,
            errno);
        return check;
    }
    return 0;
}

/* Child of check 42. */
static void queued_stop_child(int ready_fd)
{
    sigset_t only;
    uint32_t empty[2] = { 0, 0 };
    int32_t timeout[2] = { 1, 0 };
    struct pollfd entry;
    int fds[2], signal_fd;
    long long start, end, elapsed;
    long result;
    setpgid(0, 0);
    block(SIGTSTP, SIG_BLOCK);
    sigemptyset(&only);
    sigaddset(&only, SIGTSTP);
    signal_fd = signalfd(-1, &only, SFD_CLOEXEC);
    if (signal_fd < 0 || pipe(fds) != 0) _exit(10);
    if (write(ready_fd, "r", 1) != 1) _exit(10);
    end = now_ms() + 5000;
    while ((pending_word() & mask_of(SIGTSTP)) == 0)
        if (now_ms() > end) _exit(42);
        else sleep_ms(10);
    sleep_ms(100);
    entry.fd = fds[0];
    entry.events = POLLIN;
    entry.revents = 0;
    start = now_ms();
    result = syscall(NR_PPOLL, &entry, 1, timeout, empty, 8);
    elapsed = now_ms() - start;
    if (result != 0 || elapsed < 950 || elapsed > 1400) {
        fprintf(stderr, "signal-waits: ppoll %ld errno %d, %lld ms\n",
            result, errno, elapsed);
        _exit(42);
    }
    _exit(0);
}

static void check_queued_stop_in_ppoll(void)
{
    int fds[2], status;
    char byte;
    pid_t child;
    if (pipe(fds) != 0) fail(10, "pipe");
    child = fork();
    if (child < 0) fail(10, "fork");
    if (child == 0) {
        close(fds[0]);
        queued_stop_child(fds[1]);
    }
    close(fds[1]);
    if (read(fds[0], &byte, 1) != 1) fail(10, "child not ready");
    kill(child, SIGTSTP);
    if (waitpid(child, &status, WUNTRACED) != child) fail(10, "waitpid");
    if (!WIFSTOPPED(status)) {
        fprintf(stderr, "signal-waits: child status %#x\n", status);
        fail(42, "child not stopped by the queued SIGTSTP");
    }
    sleep_ms(500);
    kill(child, SIGCONT);
    if (waitpid(child, &status, 0) != child) fail(10, "waitpid");
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        fprintf(stderr, "signal-waits: child status %#x\n", status);
        fail(42, "ppoll did not go on with the time left");
    }
    close(fds[0]);
}

static void check_handler_restart(void)
{
    int fds[2];
    char byte = 0;
    pid_t child;
    long result;
    if (pipe(fds) != 0) fail(10, "pipe");
    block(SIGUSR1, SIG_UNBLOCK);
    handled = 0;
    set_handler(SIGUSR1, on_signal, 0);
    child = send_later(SIGUSR1, 200);
    errno = 0;
    result = syscall(SYS_read, fds[0], &byte, 1);
    if (result != -1 || errno != EINTR || handled != SIGUSR1)
        fail(41, "read without SA_RESTART did not end EINTR");
    reap(child);
    handled = 0;
    set_handler(SIGUSR1, on_signal, SA_RESTART);
    child = fork();
    if (child < 0) fail(10, "fork");
    if (child == 0) {
        pid_t parent = getppid();
        sleep_ms(200);
        kill(parent, SIGUSR1);
        sleep_ms(200);
        if (write(fds[1], "y", 1) != 1) _exit(1);
        _exit(0);
    }
    result = syscall(SYS_read, fds[0], &byte, 1);
    if (result != 1 || byte != 'y' || handled != SIGUSR1)
        fail(41, "read with SA_RESTART did not go on");
    reap(child);
    set_handler(SIGUSR1, SIG_DFL, 0);
    close(fds[0]);
    close(fds[1]);
}

/* SIGNAL_WAITS_VERBOSE=1 names each step on stderr (finding a hang). */
static void step(const char *name)
{
    if (getenv("SIGNAL_WAITS_VERBOSE") != 0)
        fprintf(stderr, "signal-waits: %s\n", name);
}

int main(void)
{
    alarm(20);
    step("30 pause");
    check_pause();
    step("31 rt_sigpending");
    check_pending();
    step("32 timeouts");
    check_timeouts();
    step("33 sent before");
    check_sent_before();
    step("34 sent during");
    check_sent_during();
    step("35 time64");
    check_time64();
    step("36 stop in sigsuspend");
    check_stop_in_suspend();
    step("37 ignored signal in nanosleep");
    check_ignored_in_sleep();
    step("38 SIGCHLD in read");
    check_sigchld_in_read();
    step("39 poll, ppoll, nanosleep through a stop");
    stopped_child(39, poll_through_stop);
    stopped_child(39, ppoll_through_stop);
    stopped_child(39, sleep_through_stop);
    step("40 epoll_wait through a stop");
    stopped_child(40, epoll_through_stop);
    step("41 handler restart rules");
    check_handler_restart();
    step("42 queued stop in ppoll");
    check_queued_stop_in_ppoll();
    return 0;
}
