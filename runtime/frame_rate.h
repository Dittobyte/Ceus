// Frame rate mode, tick phase, frame pacing and step-2 diagnostic counters.
#pragma once
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// Game time is counted in 1/180 s, which 30, 45 and 60 all divide evenly: a world tick is 6, and the time from one
// picture to the next is 6, 4 or 3.
#define FRAME_UNITS_PER_SECOND 180
#define FRAME_TICK_UNITS       6

// Requested frame rate (30, 45 or 60): CEUS_SMOOTH60=0/45/1 overrides ceus.ini frame_rate (default 30).
int frame_rate_wanted(void);
// Whether more pictures than world ticks are drawn (45 or 60; cached at start).
bool frame_rate_is_smooth(void);
// Target console display ticks per drawn frame, a whole number: 2 in 30 mode, 1 in 45 and 60 mode. For a time budget
// use frame_rate_period_ns(): a 45 mode picture has 1 1/3 of them.
int frame_rate_vsyncs(void);
// Target drawn frame period in ns: 33,333,334 in 30 mode, 22,222,223 in 45 mode, 16,666,667 in 60 mode.
uint64_t frame_rate_period_ns(void);
// True while the current job-graph frame is an in-between (non-tick) frame.
bool frame_rate_is_inter_frame(void);
// Where the picture being drawn lies between the previous world tick (0) and the newest one (1).
float frame_rate_blend(void);
// Game time from the last picture to this one in 1/180 s: more than usual after a picture that was left out.
int frame_rate_step_units(void);

// Install smooth-60 and/or counter hooks before guest threads start (runtime/main.c).
void frame_rate_boot(void);

#ifdef __cplusplus
}
#endif
