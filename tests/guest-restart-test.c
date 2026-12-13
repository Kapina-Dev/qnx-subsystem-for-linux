/*
 * Native test for src/guest_restart.c: a restarted timed call's changed
 * argument register is put back when the restarted call returns (Linux
 * ARM keeps r1-r6 across svc).
 *
 *   guest-restart-test
 *
 * A passing case prints <case>=ok; a failing check prints
 * "guest-restart-test: <case>: <check>" on stderr and the test exits 1.
 * Built from this file and src/guest_restart.c alone
 * (scripts/build-native-probes.sh).
 */
#include "linuxemu.h"

#include <stdio.h>
#include <string.h>
#include <time.h>

#define NR_POLL 168u
#define NR_FUTEX 240u
#define NR_CLOCK_NANOSLEEP 265u

static const char *current_case;

#define CHECK(cond) \
    do { \
        if (!(cond)) { \
            fprintf(stderr, "guest-restart-test: %s: %s (line %d)\n", \
                current_case, #cond, __LINE__); \
            return 1; \
        } \
    } while (0)

static const struct timespec half_second = { 0, 500000000L };

/* A context stopped at an svc: pc past it, as the trap leaves it. */
static void at_svc(ucontext_t *context, uint32_t sp, uint32_t pc)
{
    memset(context, 0, sizeof(*context));
    context->uc_mcontext.cpu.gpr[13] = sp;
    context->uc_mcontext.cpu.gpr[15] = pc + 4u;
}

/* The rewind the signal path makes after a successful rewrite. */
static void rewind_svc(ucontext_t *context)
{
    context->uc_mcontext.cpu.gpr[15] -= 4u;
}

/* The trap's return from the re-executed svc. */
static void svc_returned(ucontext_t *context, uint32_t number)
{
    context->uc_mcontext.cpu.gpr[15] += 4u;
    guest_restart_returned(context, number);
}

static int poll_restored(void)
{
    ucontext_t context;
    uint32_t *r = context.uc_mcontext.cpu.gpr;
    current_case = "poll_restored";
    at_svc(&context, 0x1000u, 0x2000u);
    r[2] = 1000u;
    guest_restart_deadline_after(NR_POLL, &half_second);
    CHECK(guest_restart_rewrite(&context, NR_POLL) == 1);
    CHECK(r[2] != 1000u && r[2] <= 500u);
    rewind_svc(&context);
    guest_restart_deadline_after(NR_POLL, &half_second);
    svc_returned(&context, NR_POLL);
    CHECK(r[2] == 1000u);
    printf("%s=ok\n", current_case);
    return 0;
}

static int futex_twice(void)
{
    ucontext_t context;
    uint32_t *r = context.uc_mcontext.cpu.gpr;
    current_case = "futex_twice";
    at_svc(&context, 0x1000u, 0x2000u);
    r[3] = 0xabc0u;
    guest_restart_deadline_after(NR_FUTEX, &half_second);
    CHECK(guest_restart_rewrite(&context, NR_FUTEX) == 1);
    CHECK(r[3] != 0xabc0u);
    rewind_svc(&context);
    /* Re-executed, interrupted again: put back, then rewritten again. */
    guest_restart_deadline_after(NR_FUTEX, &half_second);
    svc_returned(&context, NR_FUTEX);
    CHECK(r[3] == 0xabc0u);
    CHECK(guest_restart_rewrite(&context, NR_FUTEX) == 1);
    CHECK(r[3] != 0xabc0u);
    rewind_svc(&context);
    guest_restart_deadline_after(NR_FUTEX, &half_second);
    svc_returned(&context, NR_FUTEX);
    CHECK(r[3] == 0xabc0u);
    printf("%s=ok\n", current_case);
    return 0;
}

static int other_calls_untouched(void)
{
    ucontext_t context, other;
    uint32_t *r = context.uc_mcontext.cpu.gpr;
    uint32_t written;
    current_case = "other_calls_untouched";
    at_svc(&context, 0x1000u, 0x2000u);
    r[2] = 0x5550u;
    guest_restart_deadline_after(NR_CLOCK_NANOSLEEP, &half_second);
    CHECK(guest_restart_rewrite(&context, NR_CLOCK_NANOSLEEP) == 1);
    written = r[2];
    CHECK(written != 0x5550u);
    rewind_svc(&context);
    /* A handler's own calls before the restarted svc: another stack, or
       another call, are left alone and leave the kept value. */
    at_svc(&other, 0x0800u, 0x2000u);
    other.uc_mcontext.cpu.gpr[2] = written;
    other.uc_mcontext.cpu.gpr[15] -= 4u;
    svc_returned(&other, NR_CLOCK_NANOSLEEP);
    CHECK(other.uc_mcontext.cpu.gpr[2] == written);
    at_svc(&other, 0x1000u, 0x2000u);
    other.uc_mcontext.cpu.gpr[2] = written;
    other.uc_mcontext.cpu.gpr[15] -= 4u;
    svc_returned(&other, NR_POLL);
    CHECK(other.uc_mcontext.cpu.gpr[2] == written);
    svc_returned(&context, NR_CLOCK_NANOSLEEP);
    CHECK(r[2] == 0x5550u);
    /* Kept once: a later return at the same place changes nothing. */
    r[2] = written;
    rewind_svc(&context);
    svc_returned(&context, NR_CLOCK_NANOSLEEP);
    CHECK(r[2] == written);
    printf("%s=ok\n", current_case);
    return 0;
}

static int untimed_unchanged(void)
{
    ucontext_t context;
    uint32_t *r = context.uc_mcontext.cpu.gpr;
    current_case = "untimed_unchanged";
    at_svc(&context, 0x1000u, 0x2000u);
    r[3] = 0u;
    guest_restart_deadline_set(NR_FUTEX, 0);
    CHECK(guest_restart_rewrite(&context, NR_FUTEX) == 1);
    CHECK(r[3] == 0u);
    rewind_svc(&context);
    svc_returned(&context, NR_FUTEX);
    CHECK(r[3] == 0u);
    printf("%s=ok\n", current_case);
    return 0;
}

int main(void)
{
    int failed = 0;
    failed |= poll_restored();
    failed |= futex_twice();
    failed |= other_calls_untouched();
    failed |= untimed_unchanged();
    return failed;
}
