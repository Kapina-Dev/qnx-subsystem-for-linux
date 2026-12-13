# Live guest resolv.conf Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Guest DNS follows the phone's network: `/etc/resolv.conf` is a symlink to a core-generated `/proc/linuxemu/resolv.conf` built from QNX `confstr(_CS_RESOLVE)` on every read; a hand-written file wins.

**Architecture:** One new procfs table row and generator in the core; the installer creates the symlink (a real file only with `DNS_SERVER`); test scripts stop hard-coding a home resolver. Released as v0.2.3.

**Tech Stack:** C (gnu99, SDK gcc 4.6, QNX 8 `confstr`), POSIX sh (QNX sh), musl guest fixtures.

**Spec:** `docs/superpowers/specs/2026-12-13-live-resolv-conf-design.md`

## Global Constraints

- Generated path `/proc/linuxemu/resolv.conf`, read-only (0444), regenerated on every open; `/proc/linuxemu` lists only `resolv.conf`.
- Content: one `nameserver <ip>\n` line per `nameserver_<ip>` line of `confstr(_CS_RESOLVE)`, in QNX's order, IPv4 or IPv6 as given; none or `confstr` failing → exactly `# no resolvers reported by the phone\n`.
- Installer: without `DNS_SERVER`, `/etc/resolv.conf` is the symlink `/proc/linuxemu/resolv.conf`; with `DNS_SERVER`, a real file `nameserver $DNS_SERVER` (one line per server), as today.
- No automatic conversion of existing files; the release notes give `ln -sf /proc/linuxemu/resolv.conf /etc/resolv.conf` (run inside `alpinx`).
- Host-side scripts never write through the guest symlink: `rm -f` it before restoring a saved file (an absolute target would land on the host's `/proc`).
- Fixtures: exit code = failing check number, message on stderr with errno, `alarm(20)`, header lists the checks (pattern `guest-tests/pty-ctty.c`).
- Device: Passport per `docs/development.md`; run `sensors` first, stop below 20%. Tiered testing: targeted suites per task, full regression only in Task 3. No Android gate.
- `git add` named files only (never `-a`); never stage `root-analysis/*` or `native-probes/unix-rights-pressure.c`. Commits end with `Co-Authored-By: Claude Opus 5.5 <noreply@anthropic.com>`; no other trailers. No LAN addresses or home paths in committed files (`<passport-ip>`).

## Review Focus

1. **No network** (airplane mode, `_CS_RESOLVE` empty): the file is the comment line only, reads succeed, no crash (Task 1, check 2 via the runner's empty-case branch; a host unit of the formatter with an empty string).
2. **Long or many resolvers** (IPv6 addresses, more than 3 servers): every line is emitted, nothing truncated (Task 1 host unit with a 5-entry IPv6/IPv4 input).
3. **Hand-written file wins:** a regular `/etc/resolv.conf` is never touched by the core or by an upgrade (Task 2 installer test with `DNS_SERVER`; no core code reads `/etc/resolv.conf`).
4. **Restoring scripts with the symlink present:** python smoke and the full regression restore a real file without writing through the symlink (Task 1 python-smoke edit; Task 3 full regression `rootfs_resolver_restore=ok`).
5. **Network switch while a shell runs:** a running guest picks up the new resolvers without restart (Task 3 user check).

---

### Task 1: The generated file, its tests, and live DNS in the test scripts

**Files:**
- Modify: `src/linux_procfs_system.c` (generator next to `generate_uptime`; row in `procfs_files[]`)
- Create: `guest-tests/resolv-live.c`, `guest-tests/fixtures/resolv-live-armhf`
- Modify: `scripts/run-network-smoke.sh` (run the fixture after `socket-domain`)
- Modify: `scripts/run-python-smoke.sh:86` (symlink instead of `echo "nameserver ${DNS_SERVER:-192.168.0.1}"`; restore with `rm -f` first)
- Test (host): extend the existing procfs host test if one covers generators, else `tests/procfs-resolv-test.c` built and run by `scripts/build-native-probes.sh` / `scripts/run-native-probes.sh` like the other `tests/*.c`

**Interfaces:**
- Produces: `int procfs_format_resolvers(struct procfs_buffer *b, const char *qnx_resolve)` — formats QNX's `_CS_RESOLVE` text into resolv.conf lines (or the comment line); exported for the host test. `static int generate_resolv_conf(struct procfs_buffer *b)` reads `confstr(_CS_RESOLVE, …)` (size from a first `confstr(…, 0, 0)` call, heap buffer) and calls it.
- Produces: table row `{ "/proc/linuxemu/resolv.conf", generate_resolv_conf, 0, PROCFS_FILE, 0, 0 }` (directories come from row paths).

- [ ] **Step 1: Host unit test** `procfs-resolv-test`: input `"nameserver_192.168.0.1\n"` → `"nameserver 192.168.0.1\n"`; input `""` → `"# no resolvers reported by the phone\n"`; input `"nameserver_2001:db8::1\nnameserver_10.0.0.1\nnameserver_10.0.0.2\nnameserver_10.0.0.3\nnameserver_fe80::1%en0\n"` → five `nameserver ` lines in order; a line without the `nameserver_` prefix is skipped; input without a trailing newline still yields its line.
- [ ] **Step 2: Guest fixture** `resolv-live.c`, argv[1] = the expected file text (runner-built). Checks: 1 open+read `/proc/linuxemu/resolv.conf` succeeds; 2 content equals argv[1] exactly; 3 `stat` is a regular file, mode 0444; 4 `open(O_WRONLY)` fails with `EACCES`; 5 `opendir("/proc/linuxemu")` lists exactly `resolv.conf` (plus `.`/`..`); 6 a symlink `/tmp/resolv-live-link` → `/proc/linuxemu/resolv.conf` reads the same text (fixture creates and removes it); 7 `/proc` listing still has no stray entries broken by the new directory (`opendir("/proc")` succeeds and contains `linuxemu`).
- [ ] **Step 3: Runner** in `run-network-smoke.sh`: expected text = `getconf _CS_RESOLVE | sed -n 's/^nameserver_/nameserver /p'`, or the comment line when that is empty; run the fixture with it; `resolv-live exit=N expected=0`.
- [ ] **Step 4: Run both tests on the device, see them fail** (no row yet: check 1 fails with `ENOENT`; host test fails to link).
- [ ] **Step 5: Implement** `procfs_format_resolvers` and `generate_resolv_conf`, add the row.
- [ ] **Step 6: Python smoke:** replace the hard-coded resolver with `ln -s /proc/linuxemu/resolv.conf "$resolver"` (after `rm -f "$resolver"`); in `cleanup`, `rm -f "$resolver"` before copying the saved file back. Its DNS-using checks now go through the live file end to end.
- [ ] **Step 7: Run** `run-native-probes.sh`, `run-network-smoke.sh`, `run-procfs-smoke.sh` (`PROCFS_REQUIRE_PYTHON=1`), `run-python-smoke.sh`. Expected: all `failures=0`; the test rootfs's `/etc/resolv.conf` is byte-identical afterwards (`cmp` with a copy taken before).
- [ ] **Step 8: Commit** source, fixture source + binary, scripts, host test.

### Task 2: Installer creates the symlink

**Files:**
- Modify: `install-linuxemu.sh:14-22, 51-52, 159-161`

**Interfaces:**
- Consumes: Task 1's `/proc/linuxemu/resolv.conf` (the bundled core serves it, so the installer's own `apk add bash` run resolves through the symlink).

- [ ] **Step 1:** Keep the `DNS_SERVER` branch writing the real file. Without it, `ln -s /proc/linuxemu/resolv.conf "$stage/rootfs/etc/resolv.conf"` and drop the `192.168.0.1` fallback (an empty live list now means no network, which the generated comment reports). Update the usage text: `DNS_SERVER  pin the guest resolver (default: follow the phone's live resolvers)`.
- [ ] **Step 2: Installer test on the device** into a scratch prefix (`LINUXEMU_BUNDLE_FILE`, `LINUXEMU_PREFIX`, `LINUXEMU_PROFILE` under `$D/build/rel-test`, bundle built with `scripts/build-release-bundle.sh` from the Task 1 core): `install_rc=0`, `linuxemu_install_smoke=ok`, `ls -l rootfs/etc/resolv.conf` shows the symlink, `alpinx -c 'cat /etc/resolv.conf; wget -qO- -T 10 http://dl-cdn.alpinelinux.org/alpine/ >/dev/null && echo dns_ok'` prints the live servers and `dns_ok`. Second run with `DNS_SERVER=1.1.1.1`: a regular file `nameserver 1.1.1.1`. Delete the scratch prefix after; never touch the real install or `~/.profile`.
- [ ] **Step 3: Commit** `install-linuxemu.sh`.

### Task 3: Docs, gate, merge, release v0.2.3, install on the Passport

**Files:**
- Modify: `docs/compatibility.md` (DNS: live by default, how to pin, how to go back), `docs/FINDINGS.md` (dated entry: probe output, tests, regression, user check), `docs/capability-roadmap.md` (release table v0.2.3; "next" row moves on to Phase 7), `README.md` if it mentions DNS
- Create: `docs/release-notes-v0.2.3.md` (modelled on v0.2.2: the change, the in-place one-liner, known issues carried)
- Modify: version 0.2.3 in `install-linuxemu.sh`, `scripts/prepare-release.sh`, `scripts/build-release-bundle.sh`, `scripts/render-release-installer.sh`, `docs/release.md`

- [ ] **Step 1: Full regression** (`ssh -tt … sh scripts/run-full-regression.sh`). Expected `linuxemu_full_regression_failures=0`, `rootfs_resolver_restore=ok`.
- [ ] **Step 2: User check** (before release, on the branch core): install it into a scratch prefix as in Task 2 and keep it; the user opens it in Term49 (`<scratch prefix>/linuxemu/bin/alpinx`), runs `cat /etc/resolv.conf`, switches Wi-Fi → mobile data (or hotspot), then in the same shell `cat /etc/resolv.conf` and `apk update`. Expected: the servers change and `apk update` succeeds. Record the result, then delete the scratch prefix.
- [ ] **Step 3: Docs** as listed; commit.
- [ ] **Step 4: Merge** the branch into master by fast-forward; remove the worktree and branch.
- [ ] **Step 5: Release** by the v0.2.2 procedure (`docs/release.md`): version bump; `prepare-release.sh` with the device core and regression summary; installer test into a scratch prefix; commit "Prepare v0.2.3 release".
- [ ] **Step 6: Privacy audit and push:** `sh scripts/audit-publication.sh master` and the commit-privacy check over `origin/master..master` (authors Kapina-Dev noreply, no session trailers, no LAN addresses or home paths in the diff); push master, annotated tag `v0.2.3`, `gh release create v0.2.3 --verify-tag --latest` with the 6 assets; download back, `sha256sum -c SHA256SUMS`.
- [ ] **Step 7: Install on the Passport in place** (as for v0.2.2): back up and swap `libexec/linuxemu-core`, update `VERSION` and `COMPATIBILITY.md`, then inside `alpinx`: `ln -sf /proc/linuxemu/resolv.conf /etc/resolv.conf` (back up the old file first as `/etc/resolv.conf.pre-v0.2.3`). Verify `cat /etc/resolv.conf` shows the live servers and `apk update` works.
