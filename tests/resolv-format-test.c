/*
 * Native test for src/linux_resolv.c: QNX's confstr(_CS_RESOLVE) text
 * ("nameserver_<ip>" lines) becomes the guest's resolv.conf.
 *
 *   resolv-format-test
 *
 * A passing case prints <case>=ok; a failing check prints
 * "resolv-format-test: <case>: <check>" on stderr and the test exits 1.
 * Built from this file and src/linux_resolv.c alone
 * (scripts/build-native-probes.sh).
 */
#include "linux_resolv.h"

#include <stdio.h>
#include <string.h>

static const char *current_case;

#define CHECK(cond) \
    do { \
        if (!(cond)) { \
            fprintf(stderr, "resolv-format-test: %s: %s (line %d)\n", \
                current_case, #cond, __LINE__); \
            return 1; \
        } \
    } while (0)

static int expect(const char *name, const char *input, const char *wanted)
{
    char out[512];
    int length;

    current_case = name;
    memset(out, 'x', sizeof(out));
    length = linux_resolv_format(input, out, sizeof(out));
    CHECK(length == (int)strlen(wanted));
    CHECK(strcmp(out, wanted) == 0);
    printf("%s=ok\n", name);
    return 0;
}

int main(void)
{
    char small[8];

    if (expect("one", "nameserver_192.168.0.1\n",
            "nameserver 192.168.0.1\n")) return 1;
    if (expect("none", "", LINUX_RESOLV_NONE)) return 1;
    if (expect("null", 0, LINUX_RESOLV_NONE)) return 1;
    if (expect("many",
            "nameserver_2001:db8::1\nnameserver_10.0.0.1\n"
            "nameserver_10.0.0.2\nnameserver_10.0.0.3\n"
            "nameserver_fe80::1%en0\n",
            "nameserver 2001:db8::1\nnameserver 10.0.0.1\n"
            "nameserver 10.0.0.2\nnameserver 10.0.0.3\n"
            "nameserver fe80::1%en0\n")) return 1;
    if (expect("skip-other", "domain_example.com\nnameserver_10.0.0.1\n",
            "nameserver 10.0.0.1\n")) return 1;
    if (expect("only-other", "domain_example.com\n", LINUX_RESOLV_NONE))
        return 1;
    if (expect("no-newline", "nameserver_10.0.0.1", "nameserver 10.0.0.1\n"))
        return 1;
    if (expect("empty-value", "nameserver_\nnameserver_10.0.0.1\n",
            "nameserver 10.0.0.1\n")) return 1;

    current_case = "too-small";
    CHECK(linux_resolv_format("nameserver_10.0.0.1\n", small,
        sizeof(small)) == -1);
    printf("too-small=ok\n");
    return 0;
}
