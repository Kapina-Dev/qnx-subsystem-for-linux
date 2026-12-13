# Device installation

## Prerequisite

Install BerryCore by sw7ft first. Its `wget` and `sha256sum` commands must be
available in the QNX shell `PATH`. Linuxemu installation and use do not require
the root SSH account.

## Install

Download the installer associated with the release tag and execute it:

```sh
wget -O /tmp/install-linuxemu.sh https://github.com/Kapina-Dev/qnx-subsystem-for-linux/releases/latest/download/install-linuxemu.sh
sh /tmp/install-linuxemu.sh
```

Reconnect through SSH, or reload the current login profile:

```sh
. ~/.profile
alpinx
```

The default prefix is `/accounts/1000/shared/misc/linuxemu`. Override it with
`LINUXEMU_PREFIX` or `--prefix`.

DNS follows the phone's network. The guest's `/etc/resolv.conf` is a link
to `/proc/linuxemu/resolv.conf`, which Linuxemu fills on every read with
the phone's current DNS servers (QNX `getconf _CS_RESOLVE`). Switching
between Wi-Fi, a hotspot and mobile data needs no reinstall, and programs
that are already running pick up the new servers. To use your own servers
instead, replace the link with a plain file inside `alpinx`:

```sh
rm /etc/resolv.conf
echo 'nameserver 1.1.1.1' > /etc/resolv.conf
```

`DNS_SERVER` at install time does the same, for example
`DNS_SERVER=192.168.1.1 sh /tmp/install-linuxemu.sh`. To follow the phone
again: `ln -sf /proc/linuxemu/resolv.conf /etc/resolv.conf`. An install
from v0.2.2 or earlier that was upgraded without the installer still has
a plain file; that same command switches it to the live one.

The installer downloads the pinned runtime bundle and official Alpine 3.24.2
armhf minirootfs, verifies their SHA-256 hashes, installs Bash as the base
interactive shell, builds a staged installation, and runs a guest smoke test
before replacing an existing installation. It sets the guest `PATH` explicitly,
so installation and command execution do not depend on the QNX login path.

## Commands

- `alpinx` or `linuxemu` opens an interactive Alpine login shell.
- `linuxemu COMMAND ARG...` runs a guest command.
- `linuxemu -c 'SHELL COMMAND'` runs a guest shell command.
- `linuxemu-rollback` exchanges the current and previous installations.
- `linuxemu-uninstall` removes Linuxemu and its profile entry.

The rootfs is owned by the ordinary QNX user, and the guest starts as root
(guest ids and stored file owners, `docs/compatibility.md`). Add packages
with `apk add PACKAGE`; no extra option is needed. A reinstall unpacks a
fresh rootfs, so it starts with a fresh owner store.
