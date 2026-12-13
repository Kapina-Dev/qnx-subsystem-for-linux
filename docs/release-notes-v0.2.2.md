# Linuxemu v0.2.2

Linuxemu runs 32-bit ARM Linux applications directly on a BlackBerry 10 ARM
CPU and translates their Linux system calls to QNX, alongside a running BB10:
no reboot, no root. This release finishes the process work of Phase 6:
`waitid`, `pause` and `rt_sigtimedwait` exist, a timer or a parent-death
signal survives `exec`, a sleeping call is no longer cut short by a signal
the program ignores, and terminals, sessions and sockets answer more of
what Linux programs ask.

## Install or upgrade on the device

BerryCore by sw7ft must already be installed. As the ordinary Term49/SSH user:

```sh
wget -O /tmp/install-linuxemu.sh https://github.com/Kapina-Dev/qnx-subsystem-for-linux/releases/download/v0.2.2/install-linuxemu.sh
sh /tmp/install-linuxemu.sh
. ~/.profile
alpinx
```

The installer builds a fresh Alpine rootfs, so packages you added are not
carried over. Your previous installation, packages included, is kept and
`linuxemu-rollback` switches back to it. Installing again replaces that
saved copy.

## Changes since v0.2.1

### Processes and waits

- `waitid` works: `P_ALL`, `P_PID` and `P_PGID`, with `WEXITED`,
  `WSTOPPED`, `WCONTINUED`, `WNOHANG` and `WNOWAIT`, and Linux's
  `siginfo_t` with guest pids and uids.
- `clone` without `CLONE_VM` takes the process forms programs use:
  `CLONE_PARENT_SETTID`, `CLONE_CHILD_SETTID`, `CLONE_CHILD_CLEARTID` and
  `CLONE_SETTLS`, and a new stack with a function.
- An armed `ITIMER_REAL` and `PR_SET_PDEATHSIG` now survive `execve`, and
  the parent-death signal is delivered (within about 100 ms, by a watcher
  thread that only a process that sets one pays for).

### Signals

- `pause`, `rt_sigpending` and `rt_sigtimedwait` (also the 64-bit time
  form) exist; signals sent to the process as a whole are included.
- A signal with no handler no longer ends or shortens a sleeping call.
  `nanosleep`, `poll`, `ppoll`, `select`, `futex`, `sigsuspend`, `wait4`,
  `waitid` and the others go on with the time left when the signal is
  ignored by default, or is a stop signal that stops the process and a
  later continue. A call that ran a handler still gives `EINTR` unless the
  handler was installed with `SA_RESTART`.
- A restarted `clock_nanosleep`, `futex` or `poll` keeps the program's
  registers, as Linux does.

### `/proc` times

- `/proc/<pid>/stat`'s start time and `/proc/stat`'s `btime` follow the
  phone's adjusted clock. After a day or so of uptime they were seconds
  off, and a process could seem to start in the future.

### Terminals and sockets

- `TIOCNOTTY` gives up the controlling terminal: from the session leader it
  sends `SIGHUP` and `SIGCONT` to the terminal's foreground group, as
  Linux does.
- `getsockopt` answers `SO_DOMAIN` and `SO_PROTOCOL`, which Python's default
  `forkserver` start method reads.
- `LINUXEMU_VERBOSE` no longer gets lost across a guest `execve`.

### SIGHUP, corrected

The v0.2.0 and v0.2.1 notes said a Linux program doesn't get `SIGHUP` when
its terminal closes. That was wrong. Over SSH, when the session drops, the
guest's programs do get `SIGHUP` and end, or run their `SIGHUP` handler.
What differs is Term49: closing a Term49 window makes BB10 kill the
window's processes outright, with no `SIGHUP`. Nothing keeps running, but a
program can't save its state at that point.

## Known issues

- XSDL sometimes leaves a new client's connection unanswered for a while
  before it serves it.
- XSDL's X server has no Unix socket the guest can reach: use
  `DISPLAY=127.0.0.1:0`, not `:0`.
- `LD_PRELOAD` set in the guest reaches the phone's own loader, which
  fails with `ldd:FATAL: Could not preload library`.
- `LINUXEMU_DIAGNOSTICS` names a path on the phone, not in the guest:
  `/tmp/d.log` is written to the phone's `/tmp`.
- Closing a Term49 window kills its programs without `SIGHUP` (see above).
- QNX sends nothing to an orphaned stopped process group; Linux sends it
  `SIGHUP` and `SIGCONT`.
- Children cloned with exit signal 0 are ordinary children (the parent
  still gets `SIGCHLD` and any wait reaps them); `clone3`, pidfds,
  namespaces, and `clone` forms that share state without `CLONE_VM` are
  refused.
- `epoll_wait` runs to its timeout when its process is stopped and
  continued, where Linux returns `EINTR`.
- A `WCONTINUED` wait on a child that has already exited reports the exit.
- The parent-death signal fires when the parent process dies, not when the
  parent thread that forked the child does, and `si_pid` is the process
  itself.
- The other limits are in `linuxemu-compatibility-0.2.2.md`.

## Validation

Full regression on the Passport: all 21 suites pass
(`linuxemu_full_regression_failures=0`).

Each part-4 area has a guest test that fails on v0.2.1's core:
`waitid-clone`, `exec-lifetimes`, `signal-waits`, `session-ctty` and
`socket-domain`. Speed against the previous core, medians of 5 alternated
rounds: 200 x fork plus exec, -0.7%; 1000 x bare fork, +0.5% (inside the 5%
budget). A Term49 window closed by hand confirmed the no-`SIGHUP` behaviour
above.

Read `linuxemu-compatibility-0.2.2.md` for the supported surface and check
`SHA256SUMS` before using the attached files.
