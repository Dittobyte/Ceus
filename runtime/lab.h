// The lab: Ceus without a window, picture, sound or real time, for tests (docs/testing/lab.md). Nothing here does
// anything without --lab on the command line.
//
//   --lab=code          the game's code, its heaps and its files; no main loop. Commands call game functions.
//   --lab=frozen:FILE   the same on a saved world (lab.freeze in a full run with CEUS_BRIDGE_PORT writes it)
//   --lab               the full game with its main loop, in a time of its own (runtime/lab_full.c)
//
// What is ready when console_tick runs for the first time (for the authors of commands):
//   level code (runtime/lab.c code_init lists the calls):
//   - main, sdk and the subsdks are loaded and relocated; the SDK's and the game's static constructors have run.
//   - The game's own start code up to its main loop has run (nninitStartup, and nnMain's heaps, app settings and app
//     object), then the part of app_init that needs neither a picture nor sound, with the game's own loaders:
//     file and resource managers, app_config with all its files, moves, species, learnsets, evolutions, items, and
//     the names of species, moves and items. So the damage, catch and personal functions work as they are; the tables
//     are the game's and need no filling in.
//   - NOT there: renderer, physics, effects, sound, fonts, game manager, battle director, a save, a world.
//   - c is the game's main guest thread, with its stack and thread-local data: SDK calls work on it
//     (GetCurrentThread, light events, mutexes, StandardAllocator), and so does loading a file through the game.
//   - A function that waits for something nobody does ends as "took too long".
//   - fs_romfs_list and fs_romfs_pread work.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "console.h"

#ifdef __cplusplus
extern "C" {
#endif

enum { LAB_OFF, LAB_CODE, LAB_FROZEN, LAB_FULL };
extern int g_lab;

// ---- for commands
// Runs a command so that a crash, a FATAL or an endless loop in the game code ends as an error text for this call
// (false) and not as the end of the process. Guest memory is then back at its last kept state (lab_keep) and
// lab_generation has changed. Without --lab=code/frozen it is a plain call of fn.
bool lab_protect(ConsoleFn fn, ConsoleCall *call, char *json, size_t cap);
// Everything written to guest memory so far stays, also after an error or lab.reset. Call it once data that later
// calls need is loaded. Returns the number of pages that had changed.
unsigned lab_keep(void);
// Counts up whenever guest memory was put back. A command that remembers guest addresses compares it.
unsigned lab_generation(void);

// ---- for the runtime
bool lab_option(const char *arg);  // main.c: true if arg was a lab option
void lab_boot(void);               // main.c: before console_boot and game_hooks_boot
int lab_main(void);                // main.c: in place of ui_run
void lab_frozen_start(void);       // main.c: in place of the main thread's start
// What the kernel, the platform layer and the fatal error path ask the lab. Each keeps its own pointer, NULL without
// --lab, so tools that link one of these files need nothing of the lab.
typedef struct {
    bool (*commit)(uint64_t addr, uint64_t size);               // plat_commit: true if the lab did it
    void (*region)(uint64_t addr, uint64_t size, bool mapped);  // the game mapped / unmapped memory
    bool (*abandoned)(void);                                    // this thread's wait is to be given up
    void (*unwind)(void);                                       // a safe point: leaves an abandoned call
    void (*fatal)(const char *line);                            // a FATAL inside a protected call ends the call
} LabHooks;
extern const LabHooks *g_platform_lab, *g_kernel_lab, *g_fatal_lab;

// --lab (runtime/lab_full.c): the lab's own time, and whose turn it is. NULL otherwise; every place that uses it then
// does what it always did. wait and wake are called with g_klock held.
typedef struct KThread KThread;
typedef struct Cpu Cpu;
typedef struct {
    uint64_t (*now)(void);                              // in place of plat_now_ns, for what the game sees
    bool (*wait)(KThread *t, uint64_t until);           // until: in `now` time, ~0 for no end. false: time ran out
    void (*wake)(KThread *t);
    void (*start)(KThread *t);                          // before a thread is made (NULL: one of Ceus's own that takes part)
    void (*enter)(KThread *t);                          // the new thread itself, first thing
    void (*leave)(void);                                // and last thing (g_klock held)
    void (*sleep)(int64_t ns);                          // 0 or less: only lets others go first
    void (*timer)(void (*fn)(void), uint64_t period);   // fn runs every period ns, with g_klock held
    uint64_t (*random)(void);                           // in place of the system's random numbers
    int64_t (*date)(void);                              // in place of time(NULL)
    void (*(*gpu)(const char *name))(Cpu *c);           // in place of an NVN function, or NULL
} LabClock;
extern const LabClock *g_lab_clock;
extern void (*g_fs_lab)(uint64_t size);  // (services/fs.c) a game file was read: takes the time that takes

#ifdef __cplusplus
}
#endif
