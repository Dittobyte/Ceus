// Standalone unit test for runtime/nvn/vulkan/present_recover.h.
// Build & run:
//   clang -std=c11 -O2 -Wall -Wextra -Werror -Iruntime/nvn/vulkan tools/test_present_recover.c -o test_present_recover.exe
//   ./test_present_recover.exe
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#include "present_recover.h"

#define SEC(s) ((uint64_t)(s) * 1000000000ull)

static void test_low_latency_cap(void) {
    PresentRecoverState st = {0};
    bool disable_wait = false;

    // 1st, 2nd, 3rd consecutive recoveries within 60 s: recreate, never force FIFO
    assert(present_recover_step(&st, SEC(10), true, false, &disable_wait) == PRESENT_RECOVER_RECREATE);
    assert(!disable_wait && !st.force_fifo && !st.gave_up && st.tries == 1);

    assert(present_recover_step(&st, SEC(13), true, false, &disable_wait) == PRESENT_RECOVER_RECREATE);
    assert(!disable_wait && !st.force_fifo && !st.gave_up && st.tries == 2);

    assert(present_recover_step(&st, SEC(16), true, false, &disable_wait) == PRESENT_RECOVER_RECREATE);
    assert(!disable_wait && !st.force_fifo && !st.gave_up && st.tries == 3);

    // 4th within 60 s: give up once
    assert(present_recover_step(&st, SEC(19), true, false, &disable_wait) == PRESENT_RECOVER_GIVE_UP_ONCE);
    assert(!disable_wait && !st.force_fifo && st.gave_up);

    // 5th+ (including much later): ignore
    assert(present_recover_step(&st, SEC(22), true, false, &disable_wait) == PRESENT_RECOVER_IGNORE);
    assert(!disable_wait && !st.force_fifo && st.gave_up);

    assert(present_recover_step(&st, SEC(200), true, false, &disable_wait) == PRESENT_RECOVER_IGNORE);
    assert(!disable_wait && !st.force_fifo && st.gave_up);
}

static void test_wait_error_disables_present_wait(void) {
    PresentRecoverState st = {0};
    bool disable_wait = false;

    // Simulate repeated vkWaitForPresentKHR driver errors (e.g. Mesa ANV returning -4) every 3 s
    assert(present_recover_step(&st, SEC(5), true, true, &disable_wait) == PRESENT_RECOVER_RECREATE);
    assert(!disable_wait);

    assert(present_recover_step(&st, SEC(8), true, true, &disable_wait) == PRESENT_RECOVER_RECREATE);
    assert(!disable_wait);

    assert(present_recover_step(&st, SEC(11), true, true, &disable_wait) == PRESENT_RECOVER_RECREATE);
    assert(!disable_wait);

    // 4th triggers give-up and signals caller to disable present_wait
    assert(present_recover_step(&st, SEC(14), true, true, &disable_wait) == PRESENT_RECOVER_GIVE_UP_ONCE);
    assert(disable_wait && st.gave_up && !st.force_fifo);

    // 5th ignores and does not re-trigger disable_wait
    assert(present_recover_step(&st, SEC(17), true, true, &disable_wait) == PRESENT_RECOVER_IGNORE);
    assert(!disable_wait && st.gave_up);
}

static void test_fifo_eligible_mode(void) {
    PresentRecoverState st = {0};
    bool disable_wait = false;

    // 1st: recreate without forcing FIFO yet
    assert(present_recover_step(&st, SEC(10), false, false, &disable_wait) == PRESENT_RECOVER_RECREATE);
    assert(!disable_wait && !st.force_fifo && !st.gave_up && st.tries == 1);

    // 2nd within 60 s: switch to FIFO
    assert(present_recover_step(&st, SEC(13), false, false, &disable_wait) == PRESENT_RECOVER_RECREATE_FIFO);
    assert(!disable_wait && st.force_fifo && !st.gave_up && st.tries == 2);

    // 3rd within 60 s: recreate (already in FIFO)
    assert(present_recover_step(&st, SEC(16), false, false, &disable_wait) == PRESENT_RECOVER_RECREATE);
    assert(!disable_wait && st.force_fifo && !st.gave_up && st.tries == 3);

    // 4th within 60 s: give up once
    assert(present_recover_step(&st, SEC(19), false, true, &disable_wait) == PRESENT_RECOVER_GIVE_UP_ONCE);
    assert(disable_wait && st.force_fifo && st.gave_up);

    // 5th+: ignore
    assert(present_recover_step(&st, SEC(22), false, true, &disable_wait) == PRESENT_RECOVER_IGNORE);
    assert(!disable_wait && st.force_fifo && st.gave_up);
}

static void test_quiet_window_resets_tries(void) {
    PresentRecoverState st = {0};
    bool disable_wait = false;

    // Use all 3 tries within 60 s without giving up
    assert(present_recover_step(&st, SEC(10), true, false, &disable_wait) == PRESENT_RECOVER_RECREATE);
    assert(present_recover_step(&st, SEC(13), true, false, &disable_wait) == PRESENT_RECOVER_RECREATE);
    assert(present_recover_step(&st, SEC(16), true, false, &disable_wait) == PRESENT_RECOVER_RECREATE);
    assert(st.tries == 3 && !st.gave_up);

    // > 60 s quiet window (61 s after last fix at 16 s -> 77 s): tries resets cleanly
    assert(present_recover_step(&st, SEC(77), true, false, &disable_wait) == PRESENT_RECOVER_RECREATE);
    assert(!disable_wait && !st.gave_up && st.tries == 1);

    // Another isolated recovery hours later also starts fresh
    assert(present_recover_step(&st, SEC(3700), true, false, &disable_wait) == PRESENT_RECOVER_RECREATE);
    assert(!disable_wait && !st.gave_up && st.tries == 1);

    // Boundary check: exact 60 s (>= PRESENT_RECOVER_WINDOW_NS) also resets
    assert(present_recover_step(&st, SEC(3760), true, false, &disable_wait) == PRESENT_RECOVER_RECREATE);
    assert(!disable_wait && !st.gave_up && st.tries == 1);

    // Null output pointer is safe
    assert(present_recover_step(&st, SEC(3763), true, true, NULL) == PRESENT_RECOVER_RECREATE);
    assert(st.tries == 2);
}

int main(void) {
    test_low_latency_cap();
    test_wait_error_disables_present_wait();
    test_fifo_eligible_mode();
    test_quiet_window_resets_tries();
    printf("test_present_recover: all checks passed\n");
    return 0;
}
