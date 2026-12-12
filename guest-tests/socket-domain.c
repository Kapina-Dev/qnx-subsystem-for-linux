/*
 * SO_DOMAIN and SO_PROTOCOL (guest fixture, musl). Python's default
 * forkserver start method (multiprocessing.reduction) reads SO_DOMAIN of
 * a socket before sending it to another process.
 *
 * Checks (the exit code is the check number, also printed on stderr with
 * errno; alarm(20) ends a hang with SIGALRM):
 *   60 AF_INET/SOCK_STREAM: SO_DOMAIN AF_INET, SO_PROTOCOL IPPROTO_TCP
 *   61 AF_INET/SOCK_DGRAM: SO_PROTOCOL IPPROTO_UDP
 *   62 AF_UNIX stream and socketpair: SO_DOMAIN AF_UNIX, SO_PROTOCOL 0
 *   63 AF_INET6 stream: SO_DOMAIN AF_INET6, SO_PROTOCOL IPPROTO_TCP
 *   64 AF_NETLINK/NETLINK_ROUTE: SO_DOMAIN AF_NETLINK (16), SO_PROTOCOL 0
 *   65 an accepted TCP socket: AF_INET, IPPROTO_TCP
 *   66 the forkserver path: socketpair(AF_UNIX), SO_DOMAIN, and an
 *      optlen below 4 is EINVAL
 */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#ifndef SO_PROTOCOL
#define SO_PROTOCOL 38
#endif
#ifndef SO_DOMAIN
#define SO_DOMAIN 39
#endif
#ifndef AF_NETLINK
#define AF_NETLINK 16
#endif

static void fail(int check, const char *what)
{
    fprintf(stderr, "socket-domain check %d: %s (errno %d)\n", check, what,
        errno);
    _exit(check);
}

static void expect(int check, int fd, int domain, int protocol)
{
    int value = -1;
    socklen_t length = sizeof(value);
    if (getsockopt(fd, SOL_SOCKET, SO_DOMAIN, &value, &length) != 0)
        fail(check, "getsockopt SO_DOMAIN");
    if (value != domain || length != sizeof(value)) {
        fprintf(stderr, "domain %d expected %d\n", value, domain);
        fail(check, "SO_DOMAIN value");
    }
    value = -1;
    length = sizeof(value);
    if (getsockopt(fd, SOL_SOCKET, SO_PROTOCOL, &value, &length) != 0)
        fail(check, "getsockopt SO_PROTOCOL");
    if (value != protocol) {
        fprintf(stderr, "protocol %d expected %d\n", value, protocol);
        fail(check, "SO_PROTOCOL value");
    }
}

int main(void)
{
    int fd, pair[2], listener, client, accepted;
    struct sockaddr_in address;
    socklen_t length;
    int value;

    alarm(20);
    fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) fail(60, "socket");
    expect(60, fd, AF_INET, IPPROTO_TCP);
    close(fd);

    fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) fail(61, "socket");
    expect(61, fd, AF_INET, IPPROTO_UDP);
    close(fd);

    fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) fail(62, "socket");
    expect(62, fd, AF_UNIX, 0);
    close(fd);
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, pair) != 0) fail(62, "pair");
    expect(62, pair[0], AF_UNIX, 0);
    close(pair[0]);
    close(pair[1]);

    fd = socket(AF_INET6, SOCK_STREAM, 0);
    if (fd < 0) fail(63, "socket");
    expect(63, fd, AF_INET6, IPPROTO_TCP);
    close(fd);

    fd = socket(AF_NETLINK, SOCK_DGRAM, 0);
    if (fd < 0) fail(64, "netlink socket");
    expect(64, fd, AF_NETLINK, 0);
    close(fd);

    listener = socket(AF_INET, SOCK_STREAM, 0);
    client = socket(AF_INET, SOCK_STREAM, 0);
    if (listener < 0 || client < 0) fail(65, "socket");
    memset(&address, 0, sizeof(address));
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(listener, (struct sockaddr *)&address, sizeof(address)) != 0 ||
        listen(listener, 1) != 0)
        fail(65, "bind/listen");
    length = sizeof(address);
    if (getsockname(listener, (struct sockaddr *)&address, &length) != 0)
        fail(65, "getsockname");
    if (connect(client, (struct sockaddr *)&address, sizeof(address)) != 0)
        fail(65, "connect");
    accepted = accept(listener, 0, 0);
    if (accepted < 0) fail(65, "accept");
    expect(65, accepted, AF_INET, IPPROTO_TCP);
    close(accepted);
    close(client);
    close(listener);

    if (socketpair(AF_UNIX, SOCK_DGRAM, 0, pair) != 0) fail(66, "pair");
    expect(66, pair[1], AF_UNIX, 0);
    length = 2;
    errno = 0;
    if (getsockopt(pair[0], SOL_SOCKET, SO_DOMAIN, &value, &length) != -1 ||
        errno != EINVAL)
        fail(66, "optlen below 4 is EINVAL");
    return 0;
}
