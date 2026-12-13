#ifndef LINUX_RESOLV_H
#define LINUX_RESOLV_H

/*
 * The live guest resolv.conf: /proc/linuxemu/resolv.conf is generated on
 * every read from the phone's current resolvers (QNX confstr(_CS_RESOLVE),
 * "nameserver_<ip>" lines), and the installer points /etc/resolv.conf at
 * it (docs/superpowers/specs/2026-12-13-live-resolv-conf-design.md).
 */

#include <stddef.h>

/* The whole file when the phone reports no resolvers. */
#define LINUX_RESOLV_NONE "# no resolvers reported by the phone\n"

/* Renders QNX's _CS_RESOLVE text (0 or "" for none) as resolv.conf into
   out: one "nameserver <ip>" line per "nameserver_<ip>" line, in order;
   other or empty lines are skipped; none gives LINUX_RESOLV_NONE.  The
   length written (out is NUL-terminated), or -1 if size is too small. */
int linux_resolv_format(const char *qnx_resolve, char *out, size_t size);

/* The size of out that linux_resolv_format needs for qnx_resolve. */
size_t linux_resolv_size(const char *qnx_resolve);

#endif
