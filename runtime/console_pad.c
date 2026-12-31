// Virtual input belongs to the submitting client. The F1 tab is its own client.
// Holds last for a bounded number of game ticks, independent of Npad poll rate.
#include "console.h"
#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifndef CONSOLE_TEST
#include "hle.h"
#endif

typedef struct { void *source; uint64_t end; int32_t x, y; } Hold;
static const char *buttons[] = {"A","B","X","Y","LSTICK","RSTICK","L","R","ZL","ZR","PLUS","MINUS","LEFT","UP","RIGHT","DOWN"};
static Hold holds[18];
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static atomic_bool active;
extern _Thread_local void *console_source;

static int32_t add(int32_t v, int32_t offset) {
    v += offset;
    return v < -32767 ? -32767 : v > 32767 ? 32767 : v;
}

void console_pad_input(uint64_t *buttons, int32_t *lx, int32_t *ly, int32_t *rx, int32_t *ry) {
    if (!atomic_load_explicit(&active, memory_order_relaxed)) return;
    pthread_mutex_lock(&lock);
    uint64_t now = console_ticks();
    bool any = false;
    for (int i = 0; i < 18; i++) {
        Hold *h = &holds[i];
        if (h->end <= now) continue;
        any = true;
        if (i < 16) *buttons |= 1ULL << i;
        else {
            int32_t *x = i == 16 ? lx : rx, *y = i == 16 ? ly : ry;
            *x = add(*x, h->x);
            *y = add(*y, h->y);
        }
    }
    active = any;
    pthread_mutex_unlock(&lock);
}

void console_pad_release(void *source) {
    pthread_mutex_lock(&lock);
    for (int i = 0; i < 18; i++)
        if (!source || holds[i].source == source) holds[i] = (Hold){0};
    pthread_mutex_unlock(&lock);
}
#ifndef CONSOLE_TEST
RT_ON_RESET(console_pad_reset) { console_pad_release(NULL); }
#endif

static bool pad(ConsoleCall *c, char *out, size_t cap) {
    bool stick = !strcmp(c->argv[0], "pad.stick"), press = !strcmp(c->argv[0], "pad.press");
    if (!strcmp(c->argv[0], "pad.clear")) {
        if (c->argc != 1) { strcpy(out, "Use pad.clear"); return false; }
        console_pad_release(NULL);
        strcpy(out, "true");
        return true;
    }
    int index = 0;
    int32_t xy[2] = {0};
    long duration = 2;
    if (c->argc != (stick ? 5 : press ? 2 : 3)) goto invalid;
    if (!press) {
        char *end;
        duration = strtol(c->argv[c->argc - 1], &end, 10);
        if (*end || duration < 1 || duration > 1800) goto invalid;
    }
    if (stick) {
        if (!strcmp(c->argv[1], "L")) index = 16;
        else if (!strcmp(c->argv[1], "R")) index = 17;
        else goto invalid;
        for (int i = 0; i < 2; i++) {
            char *end;
            float x = strtof(c->argv[i+2], &end);
            if (*end || !isfinite(x) || x < -1 || x > 1) goto invalid;
            xy[i] = (int32_t)(x * 32767);
        }
    } else {
        while (index < 16 && strcmp(c->argv[1], buttons[index])) index++;
        if (index == 16) goto invalid;
    }
    pthread_mutex_lock(&lock);
    holds[index] = (Hold){console_source, console_ticks() + duration, xy[0], xy[1]};
    active = true;
    pthread_mutex_unlock(&lock);
    snprintf(out, cap, "{\"ticks\":%ld}", duration);
    return true;
invalid:
    snprintf(out, cap, "Use %s with %s", c->argv[0], stick ? "L or R, X and Y from -1 to 1 and 1-1800 ticks" :
             press ? "a button like A or PLUS" : "a button and 1-1800 ticks");
    return false;
}

void console_pad_boot(void) {
    const char *dev = getenv("CEUS_DEV"), *port = getenv("CEUS_BRIDGE_PORT");
    if ((!dev || strcmp(dev, "1")) && (!port || !*port)) return;
    unsigned flags = CONSOLE_GAME_THREAD | CONSOLE_NEEDS_TICKS | CONSOLE_CHEAT;
    console_register("pad.press", "BUTTON", "Press a button for two ticks.", flags, pad);
    console_register("pad.hold", "BUTTON TICKS", "Hold a button for up to 1800 ticks.", flags, pad);
    console_register("pad.stick", "L|R X Y TICKS", "Move a stick. Use -1 to 1, positive Y is up.", flags, pad);
    console_register("pad.clear", "", "Release all virtual buttons and sticks.", flags, pad);
}
