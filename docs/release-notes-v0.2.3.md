# Linuxemu v0.2.3

Linuxemu runs 32-bit ARM Linux applications directly on a BlackBerry 10 ARM
CPU and translates their Linux system calls to QNX, alongside a running BB10:
no reboot, no root. This release makes DNS follow the phone's network:
switching between Wi-Fi, a hotspot and mobile data no longer breaks name
lookups in Linux programs.

## Install or upgrade on the device

BerryCore by sw7ft must already be installed. As the ordinary Term49/SSH user:

```sh
wget -O /tmp/install-linuxemu.sh https://github.com/Kapina-Dev/qnx-subsystem-for-linux/releases/download/v0.2.3/install-linuxemu.sh
sh /tmp/install-linuxemu.sh
. ~/.profile
alpinx
```

The installer builds a fresh Alpine rootfs, so packages you added are not
carried over. Your previous installation, packages included, is kept and
`linuxemu-rollback` switches back to it. Installing again replaces that
saved copy.

## Changes since v0.2.2

### DNS follows the phone's network

- `/etc/resolv.conf` is now a link to `/proc/linuxemu/resolv.conf`, which
  Linuxemu fills on every read with the phone's current DNS servers. Up
  to v0.2.2 the installer wrote the servers of the moment it ran, which
  stopped working as soon as the phone changed networks.
- Programs that are already running follow a switch too: musl reads the
  file for every lookup, and the file's time is always the current time,
  so Go and glibc programs read it again as well.
- With no network the file holds only a comment, and lookups fail at once.
- Your own servers still win: replace the link with a plain file
  (`rm /etc/resolv.conf; echo 'nameserver 1.1.1.1' > /etc/resolv.conf`
  inside `alpinx`), or set `DNS_SERVER` when installing.

### Upgrading without the installer

An install upgraded by swapping in the new core keeps its old plain
`/etc/resolv.conf`. Switch it to the live one inside `alpinx`:

```sh
ln -sf /proc/linuxemu/resolv.conf /etc/resolv.conf
```

## Known issues

- XSDL sometimes leaves a new client's connection unanswered for a while
  before it serves it.
- XSDL's X server has no Unix socket the guest can reach: use
  `DISPLAY=127.0.0.1:0`, not `:0`.
- `LD_PRELOAD` set in the guest reaches the phone's own loader, which
  fails with `ldd:FATAL: Could not preload library`.
- `LINUXEMU_DIAGNOSTICS` names a path on the phone, not in the guest:
  `/tmp/d.log` is written to the phone's `/tmp`.
- Closing a Term49 window kills its programs without `SIGHUP`.
- QNX sends nothing to an orphaned stopped process group; Linux sends it
  `SIGHUP` and `SIGCONT`.
- `epoll_wait` runs to its timeout when its process is stopped and
  continued, where Linux returns `EINTR`.
- The other limits are in `linuxemu-compatibility-0.2.3.md`.

## Validation

Full regression on the Passport: all 21 suites pass
(`linuxemu_full_regression_failures=0`).

On the Passport, the guest's `/etc/resolv.conf` and its lookups were
logged every 3 seconds while the phone switched from Wi-Fi to mobile data
and back twice: the file changed to the carrier's servers within one
sample and back, and every lookup over mobile data was answered. The
installer was tested into a scratch folder with and without `DNS_SERVER`.

Read `linuxemu-compatibility-0.2.3.md` for the supported surface and check
`SHA256SUMS` before using the attached files.
