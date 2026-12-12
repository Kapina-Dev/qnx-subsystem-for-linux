# Phase 6, part 4: process lifetimes, waits and signals — Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Finish Phase 6: `waitid` and the process-style `clone` flags,
`ITIMER_REAL` and the parent-death signal across `execve` (delivered by a
watcher thread), the missing signal calls and Linux's restart rules,
session/terminal tests and small gaps — then release v0.2.2.

**Architecture:**
- **Task 1 (`src/linux_syscall.c`):** `waitid` beside `linux_wait4`,
  sharing one reap-cleanup helper; `clone` dispatch widened to a flag
  check plus a fork that applies `PARENT_SETTID`/`CHILD_SETTID`/
  `CHILD_CLEARTID`/`SETTLS`.
- **Task 2 (`src/linux_resource.c`, `src/guest_process.c`,
  `src/linuxemu.c`, `src/guest_cred.c`):** two new hidden carry variables
  set at exec and restored at start-up; an internal watcher thread for
  the parent-death signal.
- **Task 3 (`src/guest_signal.c`, `src/linux_syscall.c`,
  `src/linux_time.c`/`linux_poll.c`):** `pause`, `rt_sigpending`,
  `rt_sigtimedwait(_time64)` on the existing signal-wait channel; the
  "nothing to deliver" path restarts calls with their remaining time.
- **Task 4:** session fixture, `TIOCNOTTY`, `SO_PROTOCOL`/`SO_DOMAIN`,
  `LINUXEMU_VERBOSE` carry, compatibility docs.
- **Task 5:** full regression, speed, Term49 check, docs, merge, privacy
  audit, push, v0.2.2 release.

**Tech Stack:** C (gnu99), BB10 SDK gcc 4.6 on the Passport (`__sync`
builtins only); musl C guest fixtures (`scripts/build-guest-fixture.sh`);
POSIX sh device scripts.

**Spec:** `docs/superpowers/specs/2026-12-12-phase6d-process-lifetimes-design.md`
(approved 2026-12-12), decisions 1–3 and the designer's calls marked in
it. Parent: `docs/superpowers/specs/2026-11-29-phase6-process-depth-design.md`.

**Working method:** branch `phase6d-process-lifetimes` in worktree
`.worktrees/phase6d-process-lifetimes`. Edit on the laptop; copy changed
files to the device dev tree `/accounts/1000/shared/misc/linuxemu-dev`
with `tar -cf - <files> | ssh … 'cd <tree> && tar -xf -'` (new untracked
files must be named explicitly). SSH: `-p 2022 blackberry@<ip>` with
`-i ~/.ssh/q30/id_rsa_q30 -o IdentitiesOnly=yes
-o UserKnownHostsFile=~/.ssh/known_hosts_q30
-o HostKeyAlias=[<passport-ip>]:2022 -o HostKeyAlgorithms=+ssh-rsa
-o PubkeyAcceptedAlgorithms=+ssh-rsa`; the IP moves (was .4 on
2026-12-12) — ask the user if unreachable. Build on the device with
`sh scripts/build-native-probes.sh`. Build fixtures with
`ALPINE_ROOT=/accounts/1000/shared/misc/linuxemu/rootfs sh
scripts/build-guest-fixture.sh NAME` (the installed rootfs has gcc;
`build/fixture-rootfs` is not restored) and copy the resulting
`guest-tests/fixtures/NAME-armhf` back to the laptop to commit. Run
`sensors` before long runs (battery > 20%). Keep the pre-part core as
`build/linuxemu-pre-phase6d`.

## Global Constraints

- Hidden carry variables use the `LINUXEMU_GUEST_` prefix (dropped from
  the guest's view by `hidden_environment`):
  `LINUXEMU_GUEST_ITIMER=<value µs>,<interval µs>` (decimal) and
  `LINUXEMU_GUEST_PDEATHSIG=<linux signal>,<parent QNX pid>`.
- No new per-process cost: no thread, timer or table write unless the
  process sets a parent-death signal, or arms `ITIMER_REAL` and then
  execs. Fork, fork+exec medians within 5% of `build/linuxemu-pre-phase6d`.
- Watcher poll interval: 100 ms.
- Internal threads are named `LINUXEMU_INTERNAL_THREAD_PREFIX "<name>"`
  and block all signals (pattern: `linux_signalfd.c` collector).
- No spurious `EINTR` added; no call restarted after a handler ran
  without `SA_RESTART`.
- Every guest fixture: exit code = failing check number, message on
  stderr with errno, `alarm(20)` against hangs; file header lists the
  checks (pattern: `guest-tests/pty-ctty.c`).
- Testing is tiered: each task runs its targeted suites; full regression
  only in Task 5. No Android gate.
- `git add` named files only (never `-a`); the user's unrelated
  working-tree files (`root-analysis/…`, `native-probes/unix-rights-pressure.c`)
  are never staged. Commits end with
  `Co-Authored-By: Claude Opus 5.5 <noreply@anthropic.com>`; no session
  trailers.

## Review Focus

1. **A handler-less signal mid-sleep must not lengthen the sleep:**
   `nanosleep(1 s)` with SIGWINCH (default-ignore) sent at 300 ms returns
   0 after ~1 s, not ~1.3 s and not `EINTR` (Task 3, check 37).
2. **`WNOWAIT` must not free the guest pid:** after `waitid(WNOWAIT)`,
   `kill(pid, 0)` still succeeds and `wait4(pid)` returns the same pid
   and status (Task 1, check 13).
3. **Parent killed with `kill -9`:** the child still gets its
   parent-death signal, within 1 s (Task 2, check 22).
4. **The watcher is invisible and harmless:** `/proc/self/task` count is
   unchanged after `PR_SET_PDEATHSIG`, a fork child of an armed process
   reports `PR_GET_PDEATHSIG` 0 and gets no signal when the grandparent
   dies, and `exit_group` from an armed process returns promptly
   (Task 2, checks 24–25).
5. **A signal already pending before `rt_sigtimedwait`** (blocked, sent,
   then waited) is returned at once, including one in the process queue
   (sent by another process) (Task 3, check 33).

---

### Task 1: `waitid` and process-style `clone`

**Files:**
- Modify: `src/linux_syscall.c` (`linux_wait4` ~1922–2010; `LINUX_NR_CLONE`
  dispatch ~3211; new `#define LINUX_NR_WAITID 280`)
- Create: `guest-tests/waitid-clone.c`, `guest-tests/fixtures/waitid-clone-armhf`
- Modify: `scripts/run-process-smoke.sh` (add `run_rootfs_fixture waitid-clone`)

**Interfaces:**
- Produces: `static void reap_cleanup(pid_t qnx_child, int32_t guest_id, int host_status)`
  — the post-reap block now inline in `linux_wait4` (`wait_until_reaped`,
  `guest_pid_note_reaped`, conditional `guest_pid_release`); called by
  `linux_wait4` and by a reaping `linux_waitid`.
- Produces: `static int32_t linux_waitid(uint32_t idtype, int32_t id, void *guest_info, uint32_t options, void *guest_usage)`.

- [ ] **Step 1: Write the failing fixture `guest-tests/waitid-clone.c`** (raw `syscall()` for `waitid`/`clone`):
  - 10 setup failure.
  - 11 `waitid(P_PID, child, WEXITED)` on a child that `_exit(7)`s:
    returns 0; `si_signo == SIGCHLD`, `si_code == CLD_EXITED`,
    `si_pid == child`, `si_status == 7`, `si_uid == getuid()`.
  - 12 child killed by `SIGTERM`: `si_code == CLD_KILLED`, `si_status == SIGTERM` (15).
  - 13 `WEXITED|WNOWAIT` on an exited child: returns 0 with its pid;
    `kill(child, 0) == 0`; then `wait4(child, &st, 0, 0) == child` and
    `WEXITSTATUS(st) == 7`.
  - 14 `P_ALL|WEXITED|WNOHANG` with a child still running: returns 0,
    `si_pid == 0`, `si_signo == 0`.
  - 15 `P_PGID` with id 0 (own group) reaps a child in the group; with the
    child's own group after `setpgid(child, child)`.
  - 16 `WSTOPPED`: child `raise(SIGSTOP)` → `CLD_STOPPED`, `si_status == SIGSTOP`;
    then `kill(child, SIGCONT)` and `WCONTINUED` → `CLD_CONTINUED`.
  - 17 options without `WEXITED|WSTOPPED|WCONTINUED` → `-EINVAL`;
    `P_PIDFD` (3) → `-EINVAL`; no children → `-ECHILD`.
  - 18 fifth argument: `struct rusage` non-NULL is filled (`ru_utime` or
    `ru_stime` readable, call returns 0).
  - 19 `clone(CLONE_PARENT_SETTID|SIGCHLD, 0, &ptid, 0, 0)`: parent's
    `ptid == child pid` returned by clone; child sees `ptid == getpid()`.
  - 20 `clone(CLONE_CHILD_SETTID|SIGCHLD, 0, 0, 0, &ctid)`: in the child
    `ctid == getpid()`.
  - 21 `clone(0 /* exit signal 0 */)`: a child the parent reaps with
    plain `wait4(-1)`; parent's SIGCHLD handler ran (documented
    difference: Linux would not signal).
  - 22 `clone(CLONE_FILES|SIGCHLD)` and `clone(CLONE_NEWNS|SIGCHLD)` → `-EINVAL`;
    exit signal SIGUSR1 → `-EINVAL`.
  - 23 `__WALL` and `__WCLONE` accepted by `waitid` and `wait4` (reap an ordinary child).
- [ ] **Step 2: Build the fixture on the device and run it on the current core.**
  Run: `sh scripts/run-process-smoke.sh` — Expected: `waitid-clone exit=11` (waitid `ENOSYS`).
- [ ] **Step 3: Factor `reap_cleanup` out of `linux_wait4`** (no behaviour change); accept `__WALL` (0x40000000), `__WCLONE` (0x80000000), `__WNOTHREAD` (0x20000000) in `wait4` and ignore them.
- [ ] **Step 4: Implement `linux_waitid`.** Map idtype 0/1/2 → `P_ALL`/`P_PID`/`P_PGID` (P_PID id via `guest_pid_resolve`, must be `GUEST_PID_PROCESS` else `-ECHILD`; P_PGID id 0 → `getpgrp()`, else `guest_pid_to_qnx`); options `WEXITED`(4) `WSTOPPED`(2) `WCONTINUED`(8) `WNOHANG`(1) `WNOWAIT`(0x01000000) → host. Use the `wait4` two-step (host `waitid(…|WNOWAIT)` to learn the child, `guest_pid_peek`/`guest_pid_id` for its id, then — unless guest `WNOWAIT` — reap it with host `waitid` without `WNOWAIT` for that pid and call `reap_cleanup` for an exited/killed child). Write Linux `siginfo_t` (128 bytes: signo@0, errno@4, code@8, pid@12, uid@16, status@20) with the guest pid, guest uid (the same lookup `child_uid` in `guest_signal.c` uses) and `host_signal_to_linux` for signal statuses; `CLD_DUMPED` when the host reports a core. Fill rusage like `wait4`.
- [ ] **Step 5: Widen `clone` without `CLONE_VM`.** Accepted set: `CLONE_PARENT_SETTID` (0x00100000), `CLONE_CHILD_SETTID` (0x01000000), `CLONE_CHILD_CLEARTID` (0x00200000), `CLONE_SETTLS` (0x00080000), exit signal 0 or 17; plus the existing vfork form unchanged. Anything else without `CLONE_VM` → `-EINVAL`. One path: `linux_fork_process`, then in the parent store the child's guest pid at `ptid` (r2) if `PARENT_SETTID`; in the child store `getpid()`-guest at `ptid` too, apply `CHILD_SETTID`/`CHILD_CLEARTID` at `ctid` (r4) as `linux_fork_tid` does, and set TLS from r3 as the thread path does for `CLONE_SETTLS`. `linux_fork_tid`'s exact form must still go through it (keep or fold it).
- [ ] **Step 6: Run** `sh scripts/run-process-smoke.sh` — Expected: `waitid-clone exit=0`, suite `failures=0`.
- [ ] **Step 7: Commit** `src/linux_syscall.c guest-tests/waitid-clone.c guest-tests/fixtures/waitid-clone-armhf scripts/run-process-smoke.sh` — "Add waitid and the process-style clone flags".

### Task 2: `ITIMER_REAL` and the parent-death signal across `execve`; delivery

**Files:**
- Modify: `src/linux_resource.c` (`linux_resource_note_exec` ~393, prctl ~754–795)
- Modify: `src/guest_process.c` (exec environment build ~395–520)
- Modify: `src/linuxemu.c` (start-up, next to `guest_signal_restore_pending` ~126)
- Modify: `src/guest_cred.c` / its syscall wrappers (clear hook)
- Modify: `src/linux_resource.h` or `src/linuxemu.h` (declarations, wherever `linux_resource_after_fork` is declared)
- Create: `guest-tests/exec-lifetimes.c`, `guest-tests/fixtures/exec-lifetimes-armhf`
- Modify: `scripts/run-process-smoke.sh`

**Interfaces:**
- Produces: `int linux_resource_exec_variables(char *itimer, size_t itimer_size, char *pdeathsig, size_t pdeathsig_size)` — fills 0, 1 or 2 strings (empty string = not set); called by `guest_process.c` when building the host environment.
- Produces: `void linux_resource_restore(const char *itimer, const char *pdeathsig)` — called once at start-up from `linuxemu.c` before guest code.
- Produces: `void linux_resource_credentials_changed(void)` — clears the parent-death signal; called by the id/`capset` syscall paths when effective/fs ids or capabilities change.
- Consumes: `guest_cred_exec` result (whether the exec changed ids/caps).

- [ ] **Step 1: Write the failing fixture `guest-tests/exec-lifetimes.c`** (re-execs itself with an argv[1] mode):
  - 20 `setitimer(ITIMER_REAL, 1.5 s, interval 0)`, then `execve(self, "itimer-child", <arm time as CLOCK_MONOTONIC ns>)`: the new image's `getitimer` shows 0 < value ≤ 1.5 s; it installs a SIGALRM handler and waits in `sigsuspend` (not `pause`, which is Task 3); SIGALRM arrives 1.0–2.0 s after the original arm.
  - 21 `PR_SET_PDEATHSIG(SIGUSR1)` then `execve(self, "pdeath-get")`: `PR_GET_PDEATHSIG` reads SIGUSR1.
  - 22 three generations A → B → C, with a pipe from C to A: C sets `PR_SET_PDEATHSIG(SIGUSR1)` (handler writes one byte to the pipe) and waits in `sigsuspend`; B then does `kill(getpid(), SIGKILL)`; A's `poll` on the pipe gets the byte within 1000 ms.
  - 23 graceful parent exit: same as 22 but B `_exit(0)`; byte within 1000 ms; and C's `getppid()` is 1 by then.
  - 24 after `PR_SET_PDEATHSIG`, `/proc/self/task` lists the same number of entries as before; a child forked after it reads `PR_GET_PDEATHSIG == 0` and gets no SIGUSR1 when its parent exits (wait 500 ms).
  - 25 an armed process calling `_exit(0)` is reaped by its parent within 500 ms.
  - 26 credential change clears it: as root, `PR_SET_PDEATHSIG(SIGUSR1)`, `setresuid(1000,1000,1000)`, `PR_GET_PDEATHSIG == 0`.
  - 27 set before the parent died but parent already gone (`getppid()==1` at prctl time): no signal within 500 ms.
- [ ] **Step 2: Build and run on the current core.** Expected: `exec-lifetimes exit=20`.
- [ ] **Step 3: Carry at exec.** `linux_resource_exec_variables`: `getitimer(ITIMER_REAL)`; if armed, `LINUXEMU_GUEST_ITIMER=<value µs>,<interval µs>`; if `linux_pdeathsig != 0` and the exec doesn't change credentials, `LINUXEMU_GUEST_PDEATHSIG=<sig>,<recorded parent QNX pid>`. Call it from `guest_process.c` beside the other carried variables; drop the `itimer-exec` report from `linux_resource_note_exec` (keep the function if other code needs it, else remove it and its call at `linux_syscall.c:1812`).
- [ ] **Step 4: Restore at start-up.** `linux_resource_restore` in `linuxemu.c` right after `guest_signal_restore_pending`: re-arm `ITIMER_REAL` with the carried value (a value ≤ 0 becomes 1 µs) and interval; set `linux_pdeathsig` and the recorded parent; start the watcher if the recorded parent still equals `getppid()`, else (parent died during exec) send the signal at once.
- [ ] **Step 5: Watcher thread.** Static `pthread_t`, started on the first non-zero `PR_SET_PDEATHSIG` (records `getppid()` then) or by restore; detached, all signals blocked, named `LINUXEMU_INTERNAL_THREAD_PREFIX "pdeathsig"`; loop: `nanosleep(100 ms)`; if `linux_pdeathsig == 0` continue; if `getppid() != recorded`: `kill(getpid(), linux_signal_to_host(sig))` and exit the loop. Use `__sync` reads/writes for the shared ints. `linux_resource_after_fork` resets signal, recorded parent and "thread started" (the child has no watcher; QNX fork copies only the calling thread). Drop the `pdeathsig-delivery` report.
- [ ] **Step 6: Credential clear.** Call `linux_resource_credentials_changed()` from the `setuid`/`setresuid`/`setreuid`/`setgid`/`setresgid`/`setregid`/`setfsuid`/`setfsgid`/`capset` syscall paths when the call succeeded and euid, egid, fsuid, fsgid or the capability sets changed (compare before/after `struct guest_cred`).
- [ ] **Step 7: Run** `sh scripts/run-process-smoke.sh` and `sh scripts/run-signal-smoke.sh` — Expected: `exec-lifetimes exit=0`, both suites `failures=0`; also `prctl-exec` still 0.
- [ ] **Step 8: Commit** the files above — "Keep ITIMER_REAL and the parent-death signal across exec, and deliver it".

### Task 3: signal calls and Linux restart rules

**Files:**
- Modify: `src/guest_signal.c` (`guest_signal_suspend` ~1501, `guest_signal_deliver_pending` ~522, stop handling)
- Modify: `src/linux_syscall.c` (dispatch: 29, 176, 177, 421)
- Modify: the files that implement `nanosleep`/`clock_nanosleep`/`poll`/`select`/`ppoll`/`pselect6`/timed `futex` (find from the dispatch at `linux_syscall.c:3400–3417` and `linux_futex.c`) for deadline capture
- Create: `guest-tests/signal-waits.c`, `guest-tests/fixtures/signal-waits-armhf`
- Modify: `scripts/run-signal-smoke.sh` (run it like `pid-signals`)

**Interfaces:**
- Produces: `int32_t guest_signal_pause(void)`; `int32_t guest_signal_pending_set(void *guest_set, size_t size)`; `int32_t guest_signal_timed_wait(const void *guest_set, void *guest_info, const struct timespec *timeout /* NULL = forever */, size_t size)` (the dispatch converts 32-bit and time64 timespecs).
- Produces: `void guest_restart_deadline_set(uint32_t syscall_number, const struct timespec *absolute_monotonic)` / `int guest_restart_rewrite(ucontext_t *context, uint32_t syscall_number)` — per-thread record of the current call's deadline; the rewind path rewrites the timeout argument to what is left (0 if past) before rewinding. Where it lives (guest_thread state or a small new `src/guest_restart.c`) is the builder's call.

- [ ] **Step 1: Write the failing fixture `guest-tests/signal-waits.c`:**
  - 30 `pause()` (raw syscall 29) returns `-EINTR` after a SIGUSR1 handler runs (sent by a forked child after 200 ms).
  - 31 `rt_sigpending`: block SIGUSR1 and SIGUSR2, `raise(SIGUSR1)`, `kill(getpid(), SIGUSR2)` → set has both; an unblocked ignored signal is not in it; size 4 → `-EINVAL`.
  - 32 `rt_sigtimedwait` with a 200 ms timeout and nothing sent → `-EAGAIN` after 150–400 ms; zero timeout → `-EAGAIN` at once.
  - 33 SIGUSR1 blocked and sent by another process before the call → returned at once, `si_signo == SIGUSR1`, `si_pid` = sender's guest pid; then `rt_sigpending` no longer has it.
  - 34 blocked SIGUSR2 sent 200 ms after the call starts → returned; an unblocked SIGINT with a handler arriving first → `-EINTR`.
  - 35 `rt_sigtimedwait_time64` (421) with a 64-bit timespec behaves as 32.
  - 36 stop in a masked wait: child blocks in `sigsuspend(empty)` with a SIGUSR1 handler; parent sends SIGTSTP (default), waits for `WUNTRACED` stop, sends SIGCONT, then SIGUSR1; the child's `sigsuspend` returns `-EINTR` only after SIGUSR1 (child records which signal woke it: SIGUSR1).
  - 37 `nanosleep(1 s)` with SIGWINCH (default-ignore) sent at 300 ms returns 0 after 0.95–1.3 s.
  - 38 `read` on an empty pipe: SIGCHLD with `SIG_DFL` arrives → still blocked; data written at 500 ms is read (no `EINTR`).
  - 39 `poll(pipe, 1000 ms)` stopped (SIGSTOP) at 200 ms and continued at 400 ms returns 0 (timeout) after 0.95–1.4 s; same with `ppoll`.
  - 40 `epoll_wait` stopped and continued → `-EINTR` (Linux signal(7)).
  - 41 a handler without `SA_RESTART` still makes `read` return `-EINTR`; with `SA_RESTART` it restarts (unchanged behaviour).
- [ ] **Step 2: Build and run on the current core.** Expected: `signal-waits exit=30`.
- [ ] **Step 3: `pause`, `rt_sigpending`, `rt_sigtimedwait(_time64)`.** `pause` = `guest_signal_suspend` with the thread's current guest mask. `rt_sigpending` = (`guest_thread_pending_mask` ∪ `guest_process_pending_mask` ∪ host `sigpending` mapped by `guest_signal_from_host`) ∩ current guest mask. `rt_sigtimedwait`: take from the thread queue, process queue, then host pending (zero-timeout host `sigtimedwait`, as `linux_signalfd.c:460` does) for signals in the set; if none, sleep on the signal-wait channel (as `guest_signal_suspend` does) with the set unblocked only for the wait, re-checking after each wake, until the timeout; fill `siginfo_t` with `fill_siginfo`. Dispatch 29, 176, 177, 421.
- [ ] **Step 4: Stop signals in masked waits.** When a masked wait is woken by SIGTSTP/SIGTTIN/SIGTTOU at `SIG_DFL` (`default_action_stops`), stop the process (`kill(getpid(), SIGSTOP)` on the host) and continue the wait loop instead of returning `-EINTR`; same for the masked forms of `ppoll`/`pselect6`. `epoll_pwait` keeps `-EINTR`.
- [ ] **Step 5: Restart without a handler.** In `guest_signal_deliver_pending`'s "nothing to deliver" branch, when `r0 == -EINTR`: rewind (as the vfork branch does) if the call is in `restartable_syscall`, or is 29/179 (`pause`, `rt_sigsuspend`), or is one of 162, 265 (relative), 407 (relative), 168, 82, 142, 336, 335, 413, 414, 240 (timed `FUTEX_WAIT`) — the timed ones after `guest_restart_rewrite`. Never rewind 252/346/441 (`epoll_wait`/`epoll_pwait`/`epoll_pwait2`), 298/312 (`semop`/`semtimedop`), 177/421, inotify `read` (signal(7) list). Capture deadlines at entry of each timed call (`guest_restart_deadline_set`) with `CLOCK_MONOTONIC`.
- [ ] **Step 6: Run** `sh scripts/run-signal-smoke.sh`, `sh scripts/run-event-smoke.sh`, `sh scripts/run-terminal-time-smoke.sh`, `sh scripts/run-thread-smoke.sh` — Expected: `signal-waits exit=0`; all four suites `failures=0`.
- [ ] **Step 7: Commit** — "Add pause, rt_sigpending and rt_sigtimedwait; restart calls as Linux does".

### Task 4: sessions, controlling terminal, small gaps, compatibility docs

**Files:**
- Create: `guest-tests/session-ctty.c`, `guest-tests/fixtures/session-ctty-armhf`
- Create: `guest-tests/socket-domain.c`, `guest-tests/fixtures/socket-domain-armhf`
- Modify: `src/linux_termios.c` (`TIOCNOTTY` 0x5422)
- Modify: `src/linux_socket.c` (`getsockopt` SOL_SOCKET 38/39)
- Modify: `src/guest_process.c` (carry `LINUXEMU_VERBOSE`)
- Modify: `scripts/run-terminal-time-smoke.sh`, `scripts/run-network-smoke.sh`, `scripts/run-process-smoke.sh` (verbose check)
- Modify: `docs/compatibility.md` (new section "Sessions and the controlling terminal (Phase 6 part 4)", plus the part 4 limits)

**Interfaces:** none new across tasks.

- [ ] **Step 1: Write `guest-tests/session-ctty.c`:**
  - 50 setup failure.
  - 51 `setsid()` in a child: returns its pid; `getsid(0) == getpgrp() == getpid()`; a second `setsid()` → `EPERM`.
  - 52 the leader opens a pty slave; `ioctl(slave, TIOCSCTTY, 0) == 0`; `TIOCGSID` = its pid; a non-leader member's `TIOCSCTTY` → `EPERM`.
  - 53 `tcsetpgrp(slave, member_group)` then `tcgetpgrp` returns it.
  - 54 hang-up: the parent closes the master; the leader (SIGHUP handler) and a foreground-group member (SIGHUP handler) both get SIGHUP within 1 s.
  - 55 orphaned stopped group: a child in its own group stops itself (SIGSTOP); its parent (the only link to the session) exits; it gets SIGHUP then SIGCONT within 1 s (handlers record order).
  - 56 `TIOCNOTTY` from the leader: returns 0 and `open("/dev/tty")` then fails `ENXIO`.
  - 57 `tcsetpgrp` to a group whose leader is reaped → `EINVAL` (QNX difference, pinned).
  If 54, 55 or 56 fails on QNX and can't be fixed by a translation in `linux_termios.c`: per the spec, change the check to pin the QNX behaviour, document it, and add a roadmap follow-up — no hang-up mechanism.
- [ ] **Step 2: Write `guest-tests/socket-domain.c`:** 60 `AF_INET`/`SOCK_STREAM` → `SO_DOMAIN == AF_INET`, `SO_PROTOCOL == IPPROTO_TCP`; 61 `AF_INET`/`SOCK_DGRAM` → `IPPROTO_UDP`; 62 `AF_UNIX` stream and `socketpair` → `AF_UNIX`, 0; 63 `AF_INET6` stream → `AF_INET6`, TCP; 64 `AF_NETLINK`/`NETLINK_ROUTE` → `AF_NETLINK` (16), 0; 65 an accepted TCP socket → `AF_INET`, TCP; 66 a Python-free check of the forkserver path: `socketpair(AF_UNIX)` then `SO_DOMAIN` (what `multiprocessing.reduction` reads).
- [ ] **Step 3: Build both and run on the current core.** Expected: `session-ctty` exits at its first failing check (record which: this is the QNX evidence), `socket-domain exit=60`.
- [ ] **Step 4: `TIOCNOTTY`.** Probe what QNX offers (its `TIOCNOTTY`, or `tcsetsid(fd, -1)`); implement the Linux result for the leader (gives up the terminal; Linux also sends SIGHUP+SIGCONT to the foreground group, as on hang-up) and for a non-leader (Linux: just drops it, returns 0). Record the probe result in the compatibility section.
- [ ] **Step 5: `SO_DOMAIN`/`SO_PROTOCOL`.** In `getsockopt` SOL_SOCKET: netlink fds (`linux_netlink_is_netlink_fd`) → `AF_NETLINK` and the emulated protocol; else domain from host `getsockname` family mapped to Linux (1/2/10), protocol from domain+`SO_TYPE` (TCP 6 / UDP 17 / 0). `optlen` < 4 → `EINVAL`.
- [ ] **Step 6: `LINUXEMU_VERBOSE`.** Carry it in the exec environment like `LINUXEMU_DIAGNOSTICS` (`guest_process.c` ~470). Test in `run-process-smoke.sh`: run `LINUXEMU_VERBOSE=1` busybox `sh -c 'exec /bin/true'` and expect the verbose loader line twice (once per image) on stderr.
- [ ] **Step 7: Run** `run-terminal-time-smoke.sh`, `run-network-smoke.sh`, `run-process-smoke.sh` — Expected: `session-ctty exit=0`, `socket-domain exit=0`, verbose check ok, suites `failures=0`.
- [ ] **Step 8: Docs.** `docs/compatibility.md`: the session section (the spec's probe table, SSH hang-up works, native QNX `sh` background jobs are QNX's, the `tcsetpgrp` quirk, `TIOCNOTTY` result, Term49 window close: "pending user check" until Task 5); and the part 4 limits: thread-granular pdeathsig not modelled, 100 ms delivery latency, exit-signal-0 children ordinary, `clone3`/pidfd/namespaces `ENOSYS`/`EINVAL`, `epoll`/`sem`/`sigtimedwait` `EINTR` after stop as on Linux. Remove the now-false lines (`pause` ENOSYS, `itimer` lost across exec, pdeathsig never delivered, `rt_sigpending`/`rt_sigtimedwait` ENOSYS, stop signals ending waits).
- [ ] **Step 9: Commit** — "Pin session and terminal behaviour; TIOCNOTTY, SO_DOMAIN/SO_PROTOCOL, LINUXEMU_VERBOSE across exec".

### Task 5: gate, merge, push, release v0.2.2

**Files:**
- Modify: `docs/FINDINGS.md`, `docs/capability-roadmap.md`, `docs/compatibility.md`
- Create: `docs/release-notes-v0.2.2.md`
- Modify: version in `install-linuxemu.sh`, the 3 release scripts and `docs/release.md` (as done for v0.2.1)

- [ ] **Step 1: Full regression (tier 2)** on the device with `ssh -tt` (TMPDIR set): Expected `linuxemu_full_regression_failures=0` across the 21 suites.
- [ ] **Step 2: Speed.** Cores alternated (`build/linuxemu` vs `build/linuxemu-pre-phase6d`), 5 rounds: 200 × fork+exec `/bin/true`, 1000 × bare fork. Expected: medians within 5%. Record the table in FINDINGS.
- [ ] **Step 3: User check (Term49).** Ask the user to open Linuxemu in a Term49 window, run `sh -c 'trap "echo HUP > /tmp/term49-hup" HUP; while :; do sleep 1; done' &` and a foreground `sleep 1000`, close the window, then report whether `/tmp/term49-hup` exists and the loop is gone. Put the result in the compatibility section (replace "pending user check").
- [ ] **Step 4: Docs.** FINDINGS entry (probe table, gate, regression, speed, Term49); roadmap: part 4 status done, Phase 6 done; `docs/release-notes-v0.2.2.md` (what changed in part 4; the SIGHUP line removed; remaining known issues carried from v0.2.1 except those fixed).
- [ ] **Step 5: Commit** the docs; merge the branch into master by fast-forward; remove the worktree and branch.
- [ ] **Step 6: Release** by the v0.2.1 procedure (`docs/release.md`): version bump to 0.2.2; `LINUXEMU_BINARY=<device core, chmod 755> REGRESSION_SUMMARY=<file> RELEASE_OUTPUT_DIR=<scratch> sh scripts/prepare-release.sh <release URL>`; test the rendered installer on the device into a scratch prefix (`LINUXEMU_BUNDLE_FILE`, `LINUXEMU_PREFIX`, `LINUXEMU_PROFILE` set to a scratch folder), then delete it; commit "Prepare v0.2.2 release".
- [ ] **Step 7: Privacy audit and push.** `sh scripts/audit-publication.sh master` plus the commit-privacy check over `origin/master..master` (no session trailers, no personal data). Then push master, the annotated tag `v0.2.2`, `gh release create v0.2.2 --verify-tag --latest` with the 6 assets; download them back and run `sha256sum -c SHA256SUMS`. Expected: all OK.
