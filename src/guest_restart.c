/*
 * Restarting a timed call with the time it has left.
 *
 * A host call that returns EINTR when no guest handler runs (the signal
 * was ignored, its default ignores it or stopped the process, or another
 * thread took it) is restarted as Linux restarts it
 * (guest_signal_deliver_pending).  A timed one must not start its whole
 * timeout again: each records its deadline here at entry, on CLOCK_MONOTONIC,
 * and before the rewind its timeout argument is rewritten to what is left,
 * as Linux's restart_syscall goes on to the same deadline.
 *
 * Where Linux writes the time left back to the caller anyway (select,
 * pselect6, ppoll: fs/select.c), the guest's own timeout is rewritten.
 * Where the timeout is the caller's constant (nanosleep, clock_nanosleep,
 * futex), the register points at this thread's copy of the time left
 * instead.  The record is per thread and names the call that made it: a
 * rewrite for any other call (no record, or one left by an earlier call)
 * refuses, and the call returns EINTR as before.
 *
 * Linux ARM keeps r1-r6 across svc, and inline-asm syscall wrappers rely
 * on it, so an argument register changed for the restart (clock_nanosleep
 * r2, futex r3, poll r2) is kept here with the svc's pc and sp and put
 * back when the restarted call returns (guest_restart_returned).  One
 * kept register per thread: a handler run before the restarted svc whose
 * own call is restarted takes the slot, and the outer call then keeps the
 * changed register (as it keeps the shared time-left copy).
 */
#include "linuxemu.h"

#include <string.h>
#include <time.h>

#define LINUX_NR_SELECT 82
#define LINUX_NR_NEWSELECT 142
#define LINUX_NR_NANOSLEEP 162
#define LINUX_NR_POLL 168
#define LINUX_NR_FUTEX 240
#define LINUX_NR_CLOCK_NANOSLEEP 265
#define LINUX_NR_PSELECT6 335
#define LINUX_NR_PPOLL 336
#define LINUX_NR_CLOCK_NANOSLEEP_TIME64 407
#define LINUX_NR_PSELECT6_TIME64 413
#define LINUX_NR_PPOLL_TIME64 414

static __thread struct {
    uint32_t syscall_number;            /* 0: no record */
    int timed;
    struct timespec deadline;
    int64_t left[2];                    /* the guest-visible copy */
    uint32_t kept_number;               /* 0: no register kept */
    unsigned kept_index;
    uint32_t kept_value;                /* the guest's own value */
    uint32_t kept_written;              /* what the rewrite put there */
    uint32_t kept_pc;                   /* the svc's return address */
    uint32_t kept_sp;
} restart;

void guest_restart_deadline_set(uint32_t syscall_number,
    const struct timespec *absolute_monotonic)
{
    restart.syscall_number = syscall_number;
    restart.timed = absolute_monotonic != 0;
    if (absolute_monotonic != 0) restart.deadline = *absolute_monotonic;
}

void guest_restart_deadline_after(uint32_t syscall_number,
    const struct timespec *relative)
{
    struct timespec deadline;
    if (relative == 0 || clock_gettime(CLOCK_MONOTONIC, &deadline) != 0) {
        guest_restart_deadline_set(syscall_number, 0);
        return;
    }
    deadline.tv_sec += relative->tv_sec;
    deadline.tv_nsec += relative->tv_nsec;
    if (deadline.tv_nsec >= 1000000000L) {
        deadline.tv_sec++;
        deadline.tv_nsec -= 1000000000L;
    }
    guest_restart_deadline_set(syscall_number, &deadline);
}

static void time_left(struct timespec *left)
{
    struct timespec now;
    left->tv_sec = 0;
    left->tv_nsec = 0;
    if (clock_gettime(CLOCK_MONOTONIC, &now) != 0) return;
    if (now.tv_sec > restart.deadline.tv_sec ||
            (now.tv_sec == restart.deadline.tv_sec &&
            now.tv_nsec >= restart.deadline.tv_nsec))
        return;
    left->tv_sec = restart.deadline.tv_sec - now.tv_sec;
    left->tv_nsec = restart.deadline.tv_nsec - now.tv_nsec;
    if (left->tv_nsec < 0) {
        left->tv_sec--;
        left->tv_nsec += 1000000000L;
    }
}

static void store_timespec32(uint32_t address, const struct timespec *value)
{
    int32_t fields[2] = { (int32_t)value->tv_sec, (int32_t)value->tv_nsec };
    memcpy((void *)(uintptr_t)address, fields, sizeof(fields));
}

static void store_timespec64(uint32_t address, const struct timespec *value)
{
    int64_t fields[2] = { value->tv_sec, value->tv_nsec };
    memcpy((void *)(uintptr_t)address, fields, sizeof(fields));
}

static void store_timeval(uint32_t address, const struct timespec *value)
{
    int32_t fields[2] = { (int32_t)value->tv_sec,
        (int32_t)(value->tv_nsec / 1000) };
    memcpy((void *)(uintptr_t)address, fields, sizeof(fields));
}

/* This thread's copy, for a call whose timeout is the caller's constant. */
static uint32_t own_copy(const struct timespec *value, int time64)
{
    uint32_t address = (uint32_t)(uintptr_t)restart.left;
    if (time64) store_timespec64(address, value);
    else store_timespec32(address, value);
    return address;
}

/* Sets an argument register for the restart, keeping the guest's value. */
static void replace_register(uint32_t *registers, uint32_t syscall_number,
    unsigned index, uint32_t value)
{
    restart.kept_number = syscall_number;
    restart.kept_index = index;
    restart.kept_value = registers[index];
    restart.kept_written = value;
    restart.kept_pc = registers[15];
    restart.kept_sp = registers[13];
    registers[index] = value;
}

void guest_restart_returned(ucontext_t *context, uint32_t syscall_number)
{
    uint32_t *registers;
    if (restart.kept_number == 0) return;
    registers = context->uc_mcontext.cpu.gpr;
    if (restart.kept_number != syscall_number ||
            registers[15] != restart.kept_pc ||
            registers[13] != restart.kept_sp ||
            registers[restart.kept_index] != restart.kept_written)
        return;
    registers[restart.kept_index] = restart.kept_value;
    restart.kept_number = 0;
}

int guest_restart_rewrite(ucontext_t *context, uint32_t syscall_number)
{
    uint32_t *registers = context->uc_mcontext.cpu.gpr;
    struct timespec left;
    if (restart.syscall_number != syscall_number) return 0;
    restart.syscall_number = 0;
    if (!restart.timed) return 1;
    time_left(&left);
    switch (syscall_number) {
    case LINUX_NR_NANOSLEEP:
        registers[0] = own_copy(&left, 0);
        return 1;
    case LINUX_NR_CLOCK_NANOSLEEP:
    case LINUX_NR_CLOCK_NANOSLEEP_TIME64:
        replace_register(registers, syscall_number, 2, own_copy(&left,
            syscall_number == LINUX_NR_CLOCK_NANOSLEEP_TIME64));
        return 1;
    case LINUX_NR_FUTEX:
        replace_register(registers, syscall_number, 3, own_copy(&left, 0));
        return 1;
    case LINUX_NR_POLL: {
        /* Whole milliseconds, rounded up as poll's own timeout. */
        int64_t milliseconds = (int64_t)left.tv_sec * 1000 +
            (left.tv_nsec + 999999) / 1000000;
        replace_register(registers, syscall_number, 2,
            (uint32_t)(milliseconds > INT32_MAX ? INT32_MAX :
            milliseconds));
        return 1;
    }
    case LINUX_NR_PPOLL:
        store_timespec32(registers[2], &left);
        return 1;
    case LINUX_NR_PPOLL_TIME64:
        store_timespec64(registers[2], &left);
        return 1;
    case LINUX_NR_PSELECT6:
        store_timespec32(registers[4], &left);
        return 1;
    case LINUX_NR_PSELECT6_TIME64:
        store_timespec64(registers[4], &left);
        return 1;
    case LINUX_NR_NEWSELECT:
        store_timeval(registers[4], &left);
        return 1;
    case LINUX_NR_SELECT: {
        /* The old select's one argument: a block whose fifth word is the
           timeval pointer. */
        uint32_t block[5];
        memcpy(block, (void *)(uintptr_t)registers[0], sizeof(block));
        store_timeval(block[4], &left);
        return 1;
    }
    default:
        return 0;
    }
}
