#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

typedef struct Cpu Cpu;
typedef struct { Cpu *cpu; int argc; const char **argv; const char *line; } ConsoleCall;   // argv[0] is the command
typedef bool (*ConsoleFn)(ConsoleCall *call, char *json, size_t cap);  // true = ok. json: one JSON value, or the error text
enum { CONSOLE_GAME_THREAD = 1,   // runs on the game's main thread at a tick boundary, may call game functions
       CONSOLE_ANY_THREAD = 2,    // host state only, answered at once
       CONSOLE_CHEAT = 4,         // changes the game (listed as such)
       CONSOLE_NEEDS_WORLD = 8, CONSOLE_NEEDS_TICKS = 16 };
void console_register(const char *name, const char *args, const char *help, unsigned flags, ConsoleFn fn);
void console_set_level(int level); // before boot: 1 code, 2 frozen, 3 full (default)
void console_boot(void);          // once, before guest threads
void console_drain(Cpu *cpu);     // run queued commands without advancing time
void console_tick(Cpu *cpu);      // from the game's main loop, once per game tick; runs queued commands
int  console_submit(const char *line, void (*done)(void *user, bool ok, const char *json), void *user);  // any thread

// Register static strings at boot. submit returns 1 if accepted, 0 on rejection.
// Either way done runs once. Copy its text before returning.
enum { CONSOLE_BATCH = 256 << 10, CONSOLE_LINE = 4096, CONSOLE_RESULT = 32768 };
typedef struct { const char *name, *args, *help; unsigned flags; ConsoleFn fn; } ConsoleCommand;
const ConsoleCommand *console_command(unsigned i);
uint64_t console_ticks(void);
const char *console_spaces(const char *p);
bool console_quote(char *dst, size_t cap, const char *src);
bool console_string(const char **p, char *dst, size_t cap);
#ifdef __cplusplus
}
#endif
