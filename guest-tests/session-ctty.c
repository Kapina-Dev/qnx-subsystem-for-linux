/*
 * Sessions, the controlling terminal and hang-up (guest fixture, musl).
 * Pins what holds on QNX and what differs from Linux (docs/compatibility.md,
 * "Sessions and the controlling terminal").
 *
 * Checks (the exit code is the check number, also printed on stderr with
 * errno; alarm(20) ends a hang with SIGALRM):
 *   50 setup failed (pty, pipe, fork)
 *   51 setsid() in a child returns its pid; getsid(0) == getpgrp() ==
 *      getpid(); a second setsid() is EPERM
 *   52 the leader opens a pty slave; TIOCSCTTY gives 0; TIOCGSID is its
 *      pid; a non-leader member's TIOCSCTTY is EPERM
 *   53 tcsetpgrp(slave, member_group) then tcgetpgrp returns it
 *   54 hang-up: the master closes; the session leader (SIGHUP handler)
 *      gets SIGHUP within 1 s, and a foreground-group member that is not
 *      the leader (it has the handler too) gets nothing in the next
 *      300 ms (a shell forwards it)
 *   55 an orphaned stopped group gets neither SIGHUP nor SIGCONT within
 *      1 s: QNX does not send them (Linux does; a QNX difference, pinned,
 *      roadmap follow-up)
 *   56 TIOCNOTTY from the leader gives 0, open("/dev/tty") then fails
 *      ENXIO, and a foreground-group member (SIGHUP and SIGCONT handlers)
 *      gets SIGHUP then SIGCONT within 1 s
 *   58 TIOCNOTTY from a non-leader member gives 0 and the leader's
 *      terminal still opens through /dev/tty
 *   59 TIOCNOTTY on a descriptor that is no terminal (a pipe) is ENOTTY
 *   57 tcsetpgrp to a group whose leader is reaped is ESRCH (as Linux;
 *      QNX's own answer, EINVAL, is hidden by the guest pid translation)
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#ifndef TIOCNOTTY
#define TIOCNOTTY 0x5422
#endif

static int hup_write = -1;
static int order_write = -1;
static pid_t leader_pid;

static void fail(int check, const char *what)
{
    fprintf(stderr, "session-ctty check %d: %s (errno %d)\n", check, what,
        errno);
    _exit(check);
}

static void on_hup(int signal_number)
{
    int saved = errno;
    (void)signal_number;
    if (hup_write >= 0) (void)!write(hup_write, getpid() == leader_pid ? "L" : "M", 1);
    if (order_write >= 0) (void)!write(order_write, "H", 1);
    errno = saved;
}

static void on_cont(int signal_number)
{
    int saved = errno;
    (void)signal_number;
    if (order_write >= 0) (void)!write(order_write, "C", 1);
    errno = saved;
}

static void handler(int number, void (*function)(int))
{
    struct sigaction action;
    memset(&action, 0, sizeof(action));
    action.sa_handler = function;
    sigemptyset(&action.sa_mask);
    sigaction(number, &action, 0);
}

static int open_pty(int *master, char *name, size_t size)
{
    *master = posix_openpt(O_RDWR | O_NOCTTY);
    if (*master < 0 || grantpt(*master) != 0 || unlockpt(*master) != 0 ||
        ptsname_r(*master, name, size) != 0)
        return -1;
    return 0;
}

/* Read count bytes from fd within ms milliseconds in total. */
static int read_within(int fd, char *buffer, int count, int ms)
{
    int have = 0;
    struct timespec start, now;
    clock_gettime(CLOCK_MONOTONIC, &start);
    while (have < count) {
        struct pollfd entry;
        long elapsed;
        clock_gettime(CLOCK_MONOTONIC, &now);
        elapsed = (now.tv_sec - start.tv_sec) * 1000 +
            (now.tv_nsec - start.tv_nsec) / 1000000;
        if (elapsed >= ms) break;
        entry.fd = fd;
        entry.events = POLLIN;
        if (poll(&entry, 1, (int)(ms - elapsed)) != 1) break;
        {
            ssize_t n = read(fd, buffer + have, (size_t)(count - have));
            if (n <= 0) break;
            have += (int)n;
        }
    }
    return have;
}

/* The session leader: checks 51, 52, 53, 57, then waits for the hang-up
   (54 is judged by the parent, which closes the master). */
static void leader(const char *slave_name, int ready_write, int master,
    int hup_pipe_write)
{
    int slave, tty_session, pgrp_member, member_pipe[2], reaped;
    pid_t self, member, group_member;
    char byte;
    int status;

    close(master);
    hup_write = hup_pipe_write;
    handler(SIGHUP, on_hup);
    signal(SIGTTOU, SIG_IGN);
    self = getpid();
    leader_pid = self;
    /* The parent made this process a group leader of the test's group?
       No: it is a plain child, so setsid must succeed. */
    if (setsid() != self) fail(51, "setsid result");
    if (getsid(0) != self || getpgrp() != self || getpid() != self)
        fail(51, "getsid/getpgrp after setsid");
    errno = 0;
    if (setsid() != -1 || errno != EPERM) fail(51, "second setsid");

    slave = open(slave_name, O_RDWR);
    if (slave < 0) fail(52, "open slave");
    if (ioctl(slave, TIOCSCTTY, 0) != 0) fail(52, "TIOCSCTTY leader");
    tty_session = 0;
    if (ioctl(slave, TIOCGSID, &tty_session) != 0 || tty_session != self)
        fail(52, "TIOCGSID");
    if (pipe(member_pipe) != 0) fail(50, "pipe");
    member = fork();
    if (member < 0) fail(50, "fork member");
    if (member == 0) {
        char verdict = 'm';
        close(member_pipe[0]);
        close(ready_write);
        /* a non-leader member (same group, same session) */
        errno = 0;
        if (ioctl(slave, TIOCSCTTY, 0) != -1 || errno != EPERM)
            verdict = 'x';
        (void)!write(member_pipe[1], &verdict, 1);
        for (;;) pause();
    }
    close(member_pipe[1]);
    if (read(member_pipe[0], &byte, 1) != 1 || byte != 'm')
        fail(52, "non-leader TIOCSCTTY is not EPERM");

    /* 53: a member in its own group becomes the foreground group. */
    group_member = fork();
    if (group_member < 0) fail(50, "fork group member");
    if (group_member == 0) {
        setpgid(0, 0);
        for (;;) pause();
    }
    setpgid(group_member, group_member);
    if (tcsetpgrp(slave, group_member) != 0) fail(53, "tcsetpgrp");
    pgrp_member = tcgetpgrp(slave);
    if (pgrp_member != group_member) fail(53, "tcgetpgrp");
    if (tcsetpgrp(slave, getpgrp()) != 0 || tcgetpgrp(slave) != self)
        fail(53, "tcsetpgrp back");

    /* 57: the group's leader is reaped.  QNX itself refuses with EINVAL,
       but the guest pid is already released, so the translation answers
       ESRCH, as Linux does. */
    kill(group_member, SIGKILL);
    reaped = waitpid(group_member, &status, 0);
    if (reaped != group_member) fail(50, "reap group member");
    errno = 0;
    if (tcsetpgrp(slave, group_member) != -1 || errno != ESRCH)
        fail(57, "tcsetpgrp to a reaped group");

    byte = 'R';
    (void)!write(ready_write, &byte, 1);
    for (;;) pause();
}

static int check_hangup(void)
{
    char slave_name[64], got[4], byte;
    int master, ready[2], hup[2], status, hups;
    pid_t pid;

    if (open_pty(&master, slave_name, sizeof(slave_name)) != 0 ||
        pipe(ready) != 0 || pipe(hup) != 0)
        fail(50, "setup");
    pid = fork();
    if (pid < 0) fail(50, "fork leader");
    if (pid == 0) {
        close(ready[0]);
        close(hup[0]);
        leader(slave_name, ready[1], master, hup[1]);
        _exit(0);
    }
    close(ready[1]);
    close(hup[1]);
    if (read_within(ready[0], &byte, 1, 5000) != 1 || byte != 'R') {
        /* the leader failed: its status is the check */
        if (waitpid(pid, &status, 0) == pid && WIFEXITED(status))
            _exit(WEXITSTATUS(status));
        fail(50, "leader never became ready");
    }
    /* The leader's handler is installed first, and the member inherits it
       through fork; both are in place before the leader is ready.
       Closing the master hangs the terminal up. */
    close(master);
    hups = read_within(hup[0], got, 2, 1000);
    got[hups < 0 ? 0 : hups] = '\0';
    fprintf(stderr, "session-ctty: SIGHUP seen by \"%s\"\n", got);
    if (hups < 1 || got[0] != 'L') {
        kill(pid, SIGKILL);
        fail(54, "SIGHUP not delivered to the leader within 1 s");
    }
    if (hups == 1 && read_within(hup[0], got + 1, 1, 300) != 0) {
        kill(pid, SIGKILL);
        fail(54, "a non-leader member got SIGHUP too");
    }
    if (hups > 1) {
        kill(pid, SIGKILL);
        fail(54, "a non-leader member got SIGHUP too");
    }
    kill(pid, SIGKILL);
    waitpid(pid, &status, 0);
    return 0;
}

static int check_orphan(void)
{
    int ready[2], order[2], status;
    pid_t parent, child = 0;
    char got[4];
    int have;

    if (pipe(ready) != 0 || pipe(order) != 0) fail(50, "pipe");
    parent = fork();
    if (parent < 0) fail(50, "fork");
    if (parent == 0) {
        pid_t c;
        close(ready[0]);
        close(order[0]);
        c = fork();
        if (c < 0) _exit(50);
        if (c == 0) {
            int id = (int)getpid();
            setpgid(0, 0);
            order_write = order[1];
            handler(SIGHUP, on_hup);
            handler(SIGCONT, on_cont);
            (void)!write(ready[1], &id, sizeof(id));
            raise(SIGSTOP);
            for (;;) pause();
        }
        /* wait for the child to stop, then leave: the group is orphaned */
        if (waitpid(c, &status, WUNTRACED) != c || !WIFSTOPPED(status))
            _exit(51);
        _exit(0);
    }
    close(ready[1]);
    close(order[1]);
    if (read_within(ready[0], (char *)&child, sizeof(child), 5000) !=
        (int)sizeof(child))
        fail(55, "child did not start");
    if (waitpid(parent, &status, 0) != parent || !WIFEXITED(status) ||
        WEXITSTATUS(status) != 0)
        fail(55, "intermediate parent failed");
    have = read_within(order[0], got, 2, 1000);
    kill(child, SIGKILL);
    got[have < 0 ? 0 : have] = '\0';
    fprintf(stderr, "session-ctty: orphaned stopped group got \"%s\" "
        "(Linux: \"HC\")\n", got);
    if (have != 0) fail(55, "QNX now signals an orphaned stopped group");
    return 0;
}

static int check_notty(void)
{
    char slave_name[64];
    int master, status;
    pid_t pid;

    if (open_pty(&master, slave_name, sizeof(slave_name)) != 0)
        fail(50, "pty");
    pid = fork();
    if (pid < 0) fail(50, "fork");
    if (pid == 0) {
        int slave, tty, order[2], answer[2], plain[2];
        char got[4], verdict;
        int have;
        pid_t member;
        close(master);
        signal(SIGHUP, SIG_IGN);
        signal(SIGCONT, SIG_IGN);
        if (pipe(order) != 0 || pipe(answer) != 0 || pipe(plain) != 0)
            fail(50, "pipe");
        if (setsid() < 0) fail(50, "setsid");
        slave = open(slave_name, O_RDWR);
        if (slave < 0) fail(50, "open slave");
        if (ioctl(slave, TIOCSCTTY, 0) != 0) fail(56, "TIOCSCTTY");
        tty = open("/dev/tty", O_RDWR);
        if (tty < 0) fail(56, "/dev/tty before TIOCNOTTY");
        close(tty);
        member = fork();
        if (member < 0) fail(50, "fork member");
        if (member == 0) {
            close(order[0]);
            close(answer[0]);
            order_write = order[1];
            handler(SIGHUP, on_hup);
            handler(SIGCONT, on_cont);
            /* 58: a non-leader member gives its terminal up */
            verdict = ioctl(slave, TIOCNOTTY, 0) == 0 ? 'm' : 'x';
            (void)!write(answer[1], &verdict, 1);
            for (;;) pause();
        }
        close(answer[1]);
        if (read_within(answer[0], &verdict, 1, 5000) != 1 || verdict != 'm')
            fail(58, "TIOCNOTTY from a non-leader member");
        tty = open("/dev/tty", O_RDWR);
        if (tty < 0) fail(58, "leader's /dev/tty after a member's TIOCNOTTY");
        close(tty);
        /* 59: not a terminal */
        errno = 0;
        if (ioctl(plain[0], TIOCNOTTY, 0) != -1 || errno != ENOTTY)
            fail(59, "TIOCNOTTY on a pipe");
        /* 56: the leader gives it up */
        if (ioctl(slave, TIOCNOTTY, 0) != 0) fail(56, "TIOCNOTTY");
        errno = 0;
        tty = open("/dev/tty", O_RDWR);
        if (tty >= 0 || errno != ENXIO) fail(56, "/dev/tty after TIOCNOTTY");
        have = read_within(order[0], got, 2, 1000);
        kill(member, SIGKILL);
        got[have < 0 ? 0 : have] = '\0';
        if (have != 2 || got[0] != 'H' || got[1] != 'C') {
            fprintf(stderr, "session-ctty: member got \"%s\"\n", got);
            fail(56, "foreground group SIGHUP then SIGCONT");
        }
        _exit(0);
    }
    if (waitpid(pid, &status, 0) != pid) fail(50, "waitpid");
    close(master);
    if (!WIFEXITED(status)) fail(56, "notty child died");
    if (WEXITSTATUS(status) != 0) _exit(WEXITSTATUS(status));
    return 0;
}

int main(void)
{
    alarm(20);
    check_hangup();
    check_orphan();
    check_notty();
    return 0;
}
