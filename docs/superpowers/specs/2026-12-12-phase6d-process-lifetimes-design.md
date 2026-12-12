# Phase 6 part 4: process lifetimes, waits and signals — design

Status: design, 2026-12-12. Parent design:
`docs/superpowers/specs/2026-11-29-phase6-process-depth-design.md` (part 4
goals); roadmap `docs/capability-roadmap.md`, "Part 4 (re-scoped
2026-12-06)". Parts 1–3 are merged, pushed and released (v0.1.9); v0.2.0
and v0.2.1 followed. Local master is f88dc21.

## Intent

Close out Phase 6. Part 4 is the rest of the roadmap's process list:
the calls and signal behaviour Linux programs on BB10 still meet as
`ENOSYS`, `EINVAL` or a silent difference. It is a set of independent
fixes, built as one part in four tasks, each with its own guest tests.

The user's reason (2026-12-12): finish Phase 6 as planned, before v1.0.
No single program drives it; success is the roadmap list done, each item
pinned by a guest test, and the docs telling the truth.

## User decisions (2026-12-12)

1. **Scope: the whole roadmap list**, in the four tasks below, including
   `rt_sigpending` and `rt_sigtimedwait` (still `ENOSYS`) under signals.
   The zygote stress test is out (Android track shelved).
2. **Parent-death signal: a watcher thread** (approach A below).
3. **Part 4 ends Phase 6 with a release.** After the four tasks: commit,
   merge to master, push (after the privacy audit), and release (v0.2.2,
   the next patch number: designer's call) by the procedure used for
   v0.2.1 (`docs/release.md`). The release notes drop the SIGHUP line;
   the user's Term49 window-close check happens before the release so
   its result goes in the compatibility section; the roadmap marks
   Phase 6 done.

## Finding that reshaped the session item (probe, 2026-12-12)

The v0.2.0 and v0.2.1 release notes say "a Linux program doesn't get
SIGHUP when its terminal closes, so it keeps running after an SSH session
drops". A device probe (Passport, v0.2.1 core, laptop `ssh -tt` killed
with `kill -9`) found that **false for every SSH case tried**:

| Case | Result |
|---|---|
| guest `bash -c` loop trapping HUP, foreground of the login shell | HUP, ended |
| same, `exec`'d (session leader is the core) | HUP, ended |
| interactive guest bash (`linuxemu`), foreground job trapping HUP | HUP, ended |
| interactive guest bash, background job (`&`) trapping HUP | HUP, ended |
| interactive guest bash, foreground and background jobs with default HUP | ended |
| interactive guest bash, job stopped with Ctrl-Z | gone |
| native QNX `sh`, foreground (control) | HUP, ended |
| native QNX `sh`, background job (control) | **kept running** (QNX `sh` behaviour, not Linuxemu) |

So session/hang-up work in this part is **pinning what works with tests,
filling the remaining ioctl gap (`TIOCNOTTY`), and correcting the docs**,
not building a hang-up mechanism. The orphans seen during the Claude Code
attempt (v0.2.0) were REPLY-blocked on the QNX pipe server; that is a
different bug and is not in this part. Closing a **Term49 window** was not
tested (needs the user at the device); the user checks it once during
Task 4.

## Goals

### Task 1 — `waitid` and process-style `clone` forms

- **`waitid` (280)**, wired to the guest: `P_ALL`, `P_PID`, `P_PGID`
  (pgid 0 = caller's group, as Linux 5.4+); options `WEXITED`, `WSTOPPED`,
  `WCONTINUED`, `WNOHANG`, `WNOWAIT`, and `__WALL`/`__WCLONE`/`__WNOTHREAD`
  accepted as on Linux for ordinary children. `P_PIDFD` is `EINVAL` (no
  pidfds). No `WEXITED|WSTOPPED|WCONTINUED` bit at all is `EINVAL`.
- The `siginfo_t` written is Linux's: `si_signo` SIGCHLD, `si_code`
  `CLD_EXITED`/`CLD_KILLED`/`CLD_DUMPED`/`CLD_STOPPED`/`CLD_CONTINUED`,
  `si_pid` the **guest** pid, `si_uid` the child's **guest** uid (as the
  SIGCHLD path already reports it, `child_uid` in `guest_signal.c`),
  `si_status` the exit code or the **Linux** signal number. With
  `WNOHANG` and nothing ready: return 0 with `si_pid` 0 (and `si_signo`
  0), as Linux.
- The fifth argument (`struct rusage *`, Linux's raw syscall) is filled
  as `wait4` fills it today.
- **`WNOWAIT` leaves the child waitable and keeps its guest pid**: no
  `wait_until_reaped`, no `guest_pid_note_reaped`/`guest_pid_release`.
  A reaping `waitid` does the same cleanup `wait4` does today; the
  builder factors that cleanup out of `linux_wait4` so both use one path.
- **Process-style `clone` (no `CLONE_VM`)**: today only exact flag sets
  are accepted (plain exit signal, the fork-with-tid form, the vfork
  form). Accept any combination of `CLONE_PARENT_SETTID` (store the child's
  guest pid at `ptid` in the parent, and in the child's copy, as Linux),
  `CLONE_CHILD_SETTID`, `CLONE_CHILD_CLEARTID` and `CLONE_SETTLS` (the
  child's TLS register, as the thread path sets it), with exit signal
  SIGCHLD or 0, plus the existing vfork form. Sharing flags without
  `CLONE_VM` (`CLONE_FILES`, `CLONE_FS`, `CLONE_SIGHAND`, `CLONE_THREAD`,
  `CLONE_SYSVSEM`), `CLONE_PARENT`, `CLONE_PIDFD` and every `CLONE_NEW*`
  stay `EINVAL`, documented. An exit signal other than SIGCHLD or 0 stays
  `EINVAL` (QNX always sends SIGCHLD).
- **Exit signal 0 children are ordinary children** (designer's call, from
  the builder check). Linux makes them "clone children" (no SIGCHLD;
  plain `wait4`/`waitid` skip them without `__WCLONE`/`__WALL`). Here the
  parent still gets SIGCHLD and any wait reaps them; `__WCLONE` is
  accepted and ignored, `__WALL` and `__WNOTHREAD` likewise. Documented
  difference; no per-child flag.
- `clone3` (435) stays `ENOSYS`: glibc and musl fall back to `clone`.

### Task 2 — timers and the parent-death signal across `execve`, and delivery

- **`ITIMER_REAL` survives `execve`**, as on Linux: before the host
  `execve`, read the remaining value and interval; carry them in a hidden
  variable (`LINUXEMU_GUEST_ITIMER=<value µs>,<interval µs>`, dropped from
  the guest's view by the existing `LINUXEMU_GUEST_` rule); the new image
  re-arms the timer at start-up, before guest code runs. A remaining value
  that has reached 0 by then re-arms with the smallest positive value, so
  SIGALRM still arrives (and kills a new image that left it at default,
  as on Linux). A failed `execve` leaves the timer as it was. The existing
  `itimer-exec` unsupported report goes away.
- **The parent-death signal survives `execve`**, carried the same way
  (`LINUXEMU_GUEST_PDEATHSIG=<linux signal>,<parent QNX pid>`), and is
  cleared when the exec changes credentials (a setuid/setgid file or file
  capabilities, as Linux's `execve` does; `guest_cred_exec` already
  computes that). It is still cleared in a fork child (existing).
  It is also cleared, as on Linux, when `setuid`/`setresuid`/`setgid`/
  `setresgid`/`setfsuid`/`setfsgid` (or `capset`) change the effective or
  filesystem ids or capabilities (designer's call, from the builder
  check): a one-line hook from `guest_cred.c` to the prctl state; the
  credential calls' own results don't change.
- **Delivery: a watcher thread** (decision 2). The first non-zero
  `PR_SET_PDEATHSIG` (or a carried value at start-up) starts one internal
  thread per process. It records the parent's QNX pid at that moment
  (`getppid()`); every ~100 ms it checks `getppid()`; once that differs
  (QNX reparents an orphan to 1), it sends the stored signal to its own
  process through the same path an outside `kill` takes, and stops.
  `PR_SET_PDEATHSIG` 0 leaves the thread idle (or stops it: builder's
  choice). If the parent was already gone when the signal was set (pid
  1), it never fires — Linux behaves the same, and callers check
  `getppid()` after `prctl`.
- The watcher is internal: named with `LINUXEMU_INTERNAL_THREAD_PREFIX`
  so `/proc/<pid>/task` and thread counts hide it, all signals blocked,
  never a target of guest signal routing, never walked for robust lists,
  and it doesn't keep a process alive at `exit_group`.
- The `pdeathsig-delivery` unsupported report goes away.

### Task 3 — signals

- **`pause` (29)**: wait for a signal with the current mask, through the
  same signal-wait channel `rt_sigsuspend` uses; returns `EINTR` once a
  handler runs.
- **`rt_sigpending` (176)**: Linux's set: (thread queue ∪ process queue ∪
  host pending) ∩ blocked. `sigsetsize` other than 8 is `EINVAL`.
- **`rt_sigtimedwait` (177)**: takes a signal in the set from the thread
  queue, then the process queue (the collector's), then the host pending
  set; fills Linux `siginfo_t` (sender details when the queues have them);
  returns the Linux signal number; `EAGAIN` on timeout (a zero timeout
  polls); `EINTR` when an unblocked signal outside the set with a handler
  arrives; `EINVAL` for a bad `sigsetsize` or timeout. It sleeps on the
  signal-wait channel like `rt_sigsuspend`, with the set unblocked for
  the wait only. `rt_sigtimedwait_time64` (421) shares the code if it is
  dispatched today as a time64 alias pattern elsewhere; otherwise it
  stays `ENOSYS` (builder checks how other `_time64` calls are handled
  and follows suit).
- **Stop signals don't end a wait.** SIGTSTP, SIGTTIN and SIGTTOU at
  `SIG_DFL` reaching a masked wait (`sigsuspend`, `pause`, `ppoll`,
  `pselect6`) stop the process and the wait goes on after SIGCONT, as on
  Linux, instead of returning a bare `EINTR`. `epoll_pwait` returns
  `EINTR` after the stop, as Linux does (signal(7)).
- **No `EINTR` without a handler — match Linux's signal(7)** (designer's
  call, from the builder check). When a host call returns `EINTR` but no
  guest handler ran (the signal was ignored, defaulted to ignore,
  stopped-and-continued, or another thread took it), Linux restarts the
  call transparently. Extend the existing "nothing to deliver" path in
  `guest_signal_deliver_pending` (today it rewinds only for vfork) to
  rewind:
  - the calls in `restartable_syscall` (unchanged list);
  - `pause` and `rt_sigsuspend` (they keep waiting);
  - `nanosleep`, `clock_nanosleep` (relative), `poll`, `select`,
    `_newselect`, `ppoll`, `pselect6` and timed `futex` waits **with the
    remaining time**: the call's deadline is taken at entry and the
    timeout argument is rewritten to what is left before the rewind
    (Linux's `restart_syscall` does the same). An absolute
    `clock_nanosleep` needs no rewrite.
  - Calls signal(7) says return `EINTR` after a stop and SIGCONT even
    without a handler (`epoll_wait`, `epoll_pwait`, `semop`/`semtimedop`,
    `sigtimedwait`/`rt_sigtimedwait`, inotify `read`, `io_getevents`)
    keep returning `EINTR` there, as on Linux.
  A handler that ran keeps today's rule (`SA_RESTART` and
  `restartable_syscall`).

### Task 4 — sessions, controlling terminal, small gaps

- **Guest tests pinning session behaviour** (new fixture, terminal/time
  smoke): `setsid` (new session and group, `EPERM` for a group leader),
  `getsid`, `TIOCSCTTY` (and `EPERM` for a non-leader), `TIOCGSID`,
  `tcgetpgrp`/`tcsetpgrp`, and hang-up: a child that made a pty slave its
  controlling terminal gets SIGHUP when the master closes (session leader
  and foreground group), and an orphaned stopped group gets SIGHUP then
  SIGCONT.
- **If a session test fails on QNX** (the probe covered SSH only; a
  `TIOCSCTTY` pty whose master closes and an orphaned stopped group were
  not tried): the test pins the QNX behaviour, the difference is
  documented, and the fix goes on the roadmap as a follow-up. This part
  does not build a hang-up mechanism (designer's call, from the builder
  check).
- **`TIOCNOTTY`**: give up the controlling terminal (QNX: `tcsetsid` has
  no inverse; the builder probes what QNX offers — e.g. `ioctl` with
  QNX's own `TIOCNOTTY` — and documents the result if it can only be
  emulated as success-without-effect for a non-leader).
- **The QNX `tcsetpgrp` quirk** (found in part 1: QNX refuses `tcsetpgrp`
  to a group whose leader is reaped, `EINVAL`) is pinned by a test as a
  documented difference, not worked around in this part.
- **`SO_PROTOCOL` (38) and `SO_DOMAIN` (39)** in `getsockopt`, so
  Python's default `forkserver` start method works: domain from the
  socket's address family (`getsockname`), protocol derived from domain
  and type (`IPPROTO_TCP` for inet stream, `IPPROTO_UDP` for inet
  datagram, 0 for Unix), and the emulated netlink sockets' own protocol.
  Exactness for raw sockets is left to the builder (record at `socket()`
  if needed).
- **`LINUXEMU_VERBOSE` survives a guest `execve`**: carried like
  `LINUXEMU_DIAGNOSTICS` in `guest_process.c`.
- **Docs**: the SIGHUP release-note line is removed from the next
  release's notes and `docs/compatibility.md` gets a session/terminal
  section stating what holds (this design's probe table) and the QNX
  differences. The user checks Term49 window close once; its result goes
  in the same section.

## Non-goals

- Linux's thread-granular parent death (Linux fires when the parent
  *thread* that forked the child exits). Here: when the parent process
  is gone. Documented.
- `PR_SET_CHILD_SUBREAPER`, pidfds, `clone3`, namespaces.
- `ITIMER_VIRTUAL`/`ITIMER_PROF` (QNX refuses them; stays `EINVAL`).
- The QNX pipe-server REPLY-block orphans (separate bug).
- Making native QNX `sh` hang up its background jobs.
- The zygote fork stress (Android shelved); the Android gate is not run.
- The XSDL-session leftovers (`LD_PRELOAD` leak, `setgroups` sorting,
  `/proc/<pid>/environ` for guest root) — candidates for later, not here.

## Anti-goals

- No new cost for every process: no thread, timer or table write unless
  the process sets a parent-death signal or arms `ITIMER_REAL` before an
  exec. Fork and fork+exec benchmarks stay within part 3's numbers.
- No spurious `EINTR` introduced by the restart work, and no call
  restarted after a handler ran without `SA_RESTART`.
- No regression in the 21 suites; no change to how pids, futexes or
  credentials behave.

## Constraints

- Device: BlackBerry Passport, QNX 8.0.0, ordinary user; core built with
  the SDK gcc 4.6 (`__sync` builtins only). Battery check (`sensors`)
  before device runs.
- Testing is tiered: each task runs its targeted suites (process,
  signal, terminal/time, network for `SO_*`); the full regression runs
  once at merge. No Android gate.
- New fixtures follow the existing pattern (`guest-tests/*.c` or `.S`,
  built by the existing scripts; on the device they build in the
  installed rootfs, which has gcc). New untracked fixtures must be synced
  to the device tree explicitly.
- Hidden carry variables use the `LINUXEMU_GUEST_` prefix so
  `hidden_environment` drops them from the guest's view.
- Work on a worktree branch (`phase6d-...`), merged by fast-forward as in
  parts 1–3; no push without the privacy audit.

## Approaches considered (parent-death delivery)

- **A. Watcher thread in processes that set it — chosen.** Checks
  `getppid()` every ~100 ms. Simple, no cost elsewhere, catches a parent
  killed with `kill -9`. Cost: up to ~100 ms latency, one thread while
  armed.
- **B. The dying parent's core signals children that asked.** No
  polling, but misses `kill -9` of the parent and outside default-fatal
  signals (the core doesn't run) — the main case supervisors use it for.
- **C. A QNX process-death event (procmgr).** Instant, but the existing
  code notes procmgr events cover daemon death only, and an ordinary BB10
  user may not be allowed to subscribe; needs a probe that may fail.

The other items have one sensible way each, given the existing code
(carry variables for exec state, the signal-wait channel for waits, the
`wait4` machinery for `waitid`).

## Left to the builder

- Task order and commit split within each task.
- Watcher details: poll interval (~100 ms target), whether set-to-0 stops
  the thread, how it is started after a carried value.
- The remaining-time handling for restarted sleeps (rewrite or exclude,
  documented).
- `TIOCNOTTY` mapping after probing QNX.
- Exact fixture names and which smoke suite each joins.
- Raw-socket `SO_PROTOCOL` exactness.
