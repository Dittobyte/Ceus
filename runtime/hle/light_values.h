// The game's own light values, live: read by the renderer, changed by our lighting settings (light_values.c).
#pragma once
#include <stdbool.h>

typedef struct {
    bool valid;
    float sun_dir[3];          // the way the light travels
    float sun[3], gi[4];       // linear; gi[3]: its weight
    float fog[4];              // linear colour, alpha: as the game set them
    float fog_near, fog_far;   // metres
    float look;                // 0..1: how much of the painted light this frame has (the game's fog fades out with it)
    float dusk;                // 0 a white sun .. 1 a low, golden one
    float rain;                // 0 clear .. 1 the short fog of rain, snow and mist
} LightValues;

void light_values_get(LightValues *out);  // any thread
bool light_ao_available(void);            // true when the runtime AO hooks installed cleanly
