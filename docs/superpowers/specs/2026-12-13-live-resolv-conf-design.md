# Live guest resolv.conf: design

Date: 2026-12-13. Roadmap: the "next" release row ("A live guest
`resolv.conf`"). Size: a small change, ending with release v0.2.3.

## Intent

DNS inside Linuxemu follows the phone's network. When the phone switches
from Wi-Fi to mobile data or a hotspot, `apk`, `wget`, `git` and other
guest programs keep resolving names without a reinstall or a restart.
Today the installer writes a fixed `nameserver` line (the phone's resolver
at install time), which goes stale on the next network change: a Q20 on a
hotspot failed its install in November that way.

Automatic is the default and should be enough for most users. A user who
writes their own `/etc/resolv.conf` (for example `nameserver 1.1.1.1`)
keeps it: hand-written wins (user, 2026-12-13).

## Goals, non-goals

- Goal: the guest sees the phone's current resolvers on every lookup.
  musl rereads `/etc/resolv.conf` for each lookup, so running programs
  follow a switch too.
- Goal: a hand-written file is never overwritten or ignored.
- Non-goal: search domains, `options`, a local caching resolver,
  `/etc/hosts` changes.
- Anti-goal: the core answering `/etc/resolv.conf` itself (a user's edits
  would silently do nothing), or writes to the rootfs at every start.

## Approaches

1. **Symlink to a generated file (picked).** The installer makes
   `/etc/resolv.conf` a symlink to `/proc/linuxemu/resolv.conf`, which
   the core generates on each read from QNX's `confstr(_CS_RESOLVE)`.
   Replacing the symlink with a real file pins your own servers. Linux
   distributions do the same with systemd-resolved
   (`/etc/resolv.conf` -> `/run/systemd/resolve/stub-resolv.conf`).
2. The core intercepts `/etc/resolv.conf` itself: always live, but a
   user's file is ignored. Rejected (anti-goal).
3. `alpinx` rewrites the file at each start: running programs keep the
   old servers, and it writes the rootfs every start. Rejected.

## Design

- **Generated file.** `/proc/linuxemu/resolv.conf` (new, read-only,
  0444): one `nameserver <ip>` line per `nameserver_<ip>` line of
  `confstr(_CS_RESOLVE)` (QNX's format, IPv4 or IPv6, in its order), read
  fresh on every open. Musl uses the first three. If QNX reports none (no
  network) or `confstr` fails, the file holds only a comment line
  (`# no resolvers reported by the phone`); musl then tries 127.0.0.1 and
  lookups fail fast, as on a Linux box with no network. `/proc/linuxemu`
  is a directory listing just this file. It goes through the existing
  procfs machinery; guest symlinks into `/proc` already reach it
  (`guest_path.c`).
- **Installer.** Without `DNS_SERVER`, it creates the symlink instead of
  writing servers. With `DNS_SERVER` set, it writes a real file with that
  server, as today (a pinned choice). The install-time resolver lookup
  for the installer's own `apk` run (staging) keeps working; how it gets
  DNS before the symlink exists is the builder's to keep correct.
- **In-place upgrades** (core swapped without the installer, as on the
  Passport): no automatic conversion, since an old installer-written file
  can't be told apart from a hand-written one. The release notes give the
  one-liner (`ln -sf /proc/linuxemu/resolv.conf /etc/resolv.conf`, run in
  `alpinx`); I apply it on the Passport.
- **Docs.** compatibility.md (DNS section: live by default, how to pin,
  how to go back), release notes v0.2.3, roadmap (row done), FINDINGS
  entry.

## Testing

- Guest fixture: `/proc/linuxemu/resolv.conf` matches `getconf
  _CS_RESOLVE` (the runner passes the native output in); a symlink in a
  scratch dir to it reads the same; the file is read-only (`EACCES` on
  write open); a lookup through musl's `getaddrinfo` of a public name
  works on a networked device (skipped with a message when offline).
- Installer test into a scratch prefix: the symlink is created; with
  `DNS_SERVER` a real file.
- Full regression (release gate). The regression's
  `rootfs_resolver_restore` check compares the test rootfs's file on the
  host side and must keep working (a host can't read through the
  symlink).
- **User check before release:** with Linuxemu open, switch the Passport
  from Wi-Fi to mobile data (or a hotspot) and run `apk update` or
  `wget -qO- example.com` in the same guest shell, without restarting it.

## Left to the builder

The `/proc/linuxemu` node layout in procfs tables, the fixture's name and
check numbering, the exact comment text, and the installer's staging DNS.
