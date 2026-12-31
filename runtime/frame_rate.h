// Frame rate mode, tick phase, frame pacing and step-2 diagnostic counters.
#pragma once
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// Requested frame rate (30 or 60): CEUS_SMOOTH60=1/0 overrides ceus.ini frame_rate (default 30).
int frame_rate_wanted(void);
// Whether smooth-60 mode (30 Hz world ticks, 60 Hz presentation) is active (cached at start).
bool frame_rate_is_60(void);
// Target console display ticks per drawn frame: 1 in 60 mode, 2 in 30 mode.
int frame_rate_vsyncs(void);
// Target drawn frame period in ns: 16,666,667 in 60 mode, 33,333,334 in 30 mode.
uint64_t frame_rate_period_ns(void);
// True while the current job-graph frame is an in-between (non-tick) frame.
bool frame_rate_is_inter_frame(void);

// Install smooth-60 and/or counter hooks before guest threads start (runtime/main.c).
void frame_rate_boot(void);

#ifdef __cplusplus
}
#endif
