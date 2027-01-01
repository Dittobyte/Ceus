// Present-recovery state machine for stuck-window / VK_KHR_present_wait recovery (device.c).
// Pure C11 header with no Vulkan or SDL dependencies so tools/test_present_recover.c can test it standalone.
#pragma once

#include <stdbool.h>
#include <stdint.h>

#define PRESENT_RECOVER_WINDOW_NS 60000000000ull
#define PRESENT_RECOVER_MAX_TRIES 3

typedef enum {
    PRESENT_RECOVER_RECREATE = 0,
    PRESENT_RECOVER_RECREATE_FIFO,
    PRESENT_RECOVER_GIVE_UP_ONCE,
    PRESENT_RECOVER_IGNORE,
} PresentRecoverAction;

typedef struct {
    uint64_t last_fix_ns;
    int tries;
    bool gave_up;
    bool force_fifo;
} PresentRecoverState;

// Decide how to react when the window appears stuck or vkWaitForPresentKHR returns an error.
// - Caps consecutive recoveries within PRESENT_RECOVER_WINDOW_NS at PRESENT_RECOVER_MAX_TRIES in both
//   unlocked/low-latency mode (keep_low_latency == true) and FIFO-eligible mode (keep_low_latency == false).
// - Resets `tries` when more than PRESENT_RECOVER_WINDOW_NS has elapsed since `last_fix_ns`, so an isolated
//   recovery hours later still works.
// - In FIFO-eligible mode, switches `force_fifo` on the second recovery within the 60 s window.
// - When giving up on a driver wait error (is_wait_error == true), sets *disable_present_wait = true so
//   the caller stops querying a broken VK_KHR_present_wait implementation for the rest of the session.
static inline PresentRecoverAction present_recover_step(PresentRecoverState *st, uint64_t now_ns,
                                                        bool keep_low_latency, bool is_wait_error,
                                                        bool *disable_present_wait) {
    if (disable_present_wait) *disable_present_wait = false;
    if (st->gave_up) return PRESENT_RECOVER_IGNORE;

    bool again = st->tries > 0 && now_ns >= st->last_fix_ns &&
                 (now_ns - st->last_fix_ns) < PRESENT_RECOVER_WINDOW_NS;
    if (!again) st->tries = 0;

    if (st->tries >= PRESENT_RECOVER_MAX_TRIES) {
        st->gave_up = true;
        if (is_wait_error && disable_present_wait) *disable_present_wait = true;
        return PRESENT_RECOVER_GIVE_UP_ONCE;
    }

    st->tries++;
    st->last_fix_ns = now_ns;

    if (!keep_low_latency && again && !st->force_fifo) {
        st->force_fifo = true;
        return PRESENT_RECOVER_RECREATE_FIFO;
    }
    return PRESENT_RECOVER_RECREATE;
}
