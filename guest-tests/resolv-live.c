/*
 * The live guest resolv.conf (guest fixture, musl): /proc/linuxemu/
 * resolv.conf is generated from the phone's current resolvers (QNX
 * confstr(_CS_RESOLVE)) on every read; the installer points
 * /etc/resolv.conf at it.
 *
 *   resolv-live <expected file text>
 *
 * The runner builds the expected text from `getconf _CS_RESOLVE`.
 * Checks (the exit code is the check number, also printed on stderr with
 * errno; alarm(20) ends a hang with SIGALRM):
 *   1 open and read /proc/linuxemu/resolv.conf
 *   2 its text equals argv[1]
 *   3 stat: a regular file, mode 0444
 *   4 open for writing fails with EACCES
 *   5 /proc/linuxemu lists exactly resolv.conf (besides . and ..)
 *   6 a symlink in /tmp to it reads the same text
 *   7 /proc lists linuxemu
 *   8 st_mtime is now (within 2 s) and moves on: resolvers that reload
 *     on an mtime change (Go, glibc) see a network switch
 */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define LIVE "/proc/linuxemu/resolv.conf"
#define LINK "/tmp/resolv-live-link"

static void fail(int check, const char *what)
{
    fprintf(stderr, "resolv-live check %d: %s (errno %d)\n", check, what,
        errno);
    unlink(LINK);
    _exit(check);
}

static ssize_t slurp(const char *path, char *buffer, size_t size)
{
    size_t used = 0;
    int fd = open(path, O_RDONLY);
    if (fd < 0) return -1;
    for (;;) {
        ssize_t got = read(fd, buffer + used, size - 1 - used);
        if (got < 0) { close(fd); return -1; }
        if (got == 0) break;
        used += (size_t)got;
        if (used == size - 1) break;
    }
    close(fd);
    buffer[used] = 0;
    return (ssize_t)used;
}

static int lists(const char *directory, const char *name, int *others)
{
    DIR *d = opendir(directory);
    struct dirent *e;
    int found = 0;
    if (!d) return -1;
    *others = 0;
    while ((e = readdir(d)) != 0) {
        if (strcmp(e->d_name, ".") == 0 || strcmp(e->d_name, "..") == 0)
            continue;
        if (strcmp(e->d_name, name) == 0) found = 1;
        else ++*others;
    }
    closedir(d);
    return found;
}

int main(int argc, char **argv)
{
    static char text[4096], again[4096];
    struct stat st;
    int others;

    alarm(20);
    if (argc != 2) {
        fprintf(stderr, "usage: resolv-live <expected text>\n");
        return 100;
    }
    if (slurp(LIVE, text, sizeof(text)) < 0) fail(1, "read " LIVE);
    if (strcmp(text, argv[1]) != 0) {
        fprintf(stderr, "got:\n%s\nexpected:\n%s\n", text, argv[1]);
        errno = 0;
        fail(2, "text differs");
    }
    if (stat(LIVE, &st) != 0) fail(3, "stat");
    if (!S_ISREG(st.st_mode) || (st.st_mode & 07777) != 0444) {
        errno = 0;
        fail(3, "not a regular 0444 file");
    }
    errno = 0;
    if (open(LIVE, O_WRONLY) >= 0 || errno != EACCES)
        fail(4, "open for writing did not fail with EACCES");
    if (lists("/proc/linuxemu", "resolv.conf", &others) != 1 || others != 0) {
        errno = 0;
        fail(5, "/proc/linuxemu listing");
    }
    unlink(LINK);
    if (symlink(LIVE, LINK) != 0) fail(6, "symlink");
    if (slurp(LINK, again, sizeof(again)) < 0) fail(6, "read through link");
    unlink(LINK);
    if (strcmp(again, text) != 0) { errno = 0; fail(6, "link text differs"); }
    if (lists("/proc", "linuxemu", &others) != 1) {
        errno = 0;
        fail(7, "/proc does not list linuxemu");
    }
    {
        struct stat later;
        struct timespec pause_time = { 1, 200000000L };
        time_t now = time(0);
        if (stat(LIVE, &st) != 0) fail(8, "stat");
        if (st.st_mtime < now - 2 || st.st_mtime > now + 2) {
            fprintf(stderr, "mtime %lld, now %lld\n",
                (long long)st.st_mtime, (long long)now);
            errno = 0;
            fail(8, "st_mtime is not now");
        }
        nanosleep(&pause_time, 0);
        if (stat(LIVE, &later) != 0) fail(8, "second stat");
        if (later.st_mtime <= st.st_mtime) {
            errno = 0;
            fail(8, "st_mtime did not move on");
        }
    }
    return 0;
}
