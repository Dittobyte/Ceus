// Both the F1 tab and the loopback bridge use this queue. Only the consumer has a Cpu.
// Never hold the queue lock across a command (in particular, a lab pause) or a reply.
#include "console.h"
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifndef CONSOLE_TEST
#include "hook.h"
#include "frame_rate.h"
#include "lab.h"
#include <SDL3/SDL.h>
#endif

enum { MAX_COMMANDS = 256, MAX_PENDING = 64, MAX_BATCH = 1024, BATCH_RESULT = 4 << 20 };
static ConsoleCommand registry[MAX_COMMANDS];
static atomic_uint count;
static int level = 3;
static atomic_ullong ticks;
static const char *levels[] = {"", "code", "frozen", "full"};
void console_set_level(int n) { if (n >= 1 && n <= 3) level = n; }
uint64_t console_ticks(void) { return atomic_load(&ticks); }
const ConsoleCommand *console_command(unsigned i) { return i < atomic_load(&count) ? registry + i : NULL; }

static const ConsoleCommand *lookup(const char *name) {
    for (unsigned i = 0; i < count; i++) if (!strcmp(name, registry[i].name)) return registry + i;
    return NULL;
}

void console_register(const char *name, const char *args, const char *help, unsigned flags, ConsoleFn fn) {
    unsigned i = count;
    if (!name || !*name || !fn || i >= MAX_COMMANDS || lookup(name)) return;
    registry[i] = (ConsoleCommand){name, args ? args : "", help ? help : "", flags, fn};
    count = i + 1;
}

static int needs(unsigned flags) {
    return flags & CONSOLE_NEEDS_TICKS ? 3 : flags & CONSOLE_NEEDS_WORLD ? 2 : 1;
}

static bool fail(char *out, size_t cap, const char *why) {
    snprintf(out, cap, "%s", why);
    return false;
}

static bool ping(ConsoleCall *c, char *out, size_t cap) {
    if (c->argc != 1) return fail(out, cap, "Use ping");
    strcpy(out, "\"pong\"");
    return true;
}

static bool state(ConsoleCall *c, char *out, size_t cap) {
    if (c->argc != 1) return fail(out, cap, "Use state");
    char area[128] = "null";
    const char *phase = level < 3 ? levels[level] : ticks ? "unknown" : "boot";
#ifndef CONSOLE_TEST
    extern bool console_in_field(Cpu *, char *, size_t);
    if (level == 3 && c->cpu && console_in_field(c->cpu, area, sizeof area)) phase = "field";
#endif
    snprintf(out, cap, "{\"phase\":\"%s\",\"area\":%s,\"tick\":%llu}",
             phase, area, (unsigned long long)ticks);
    return true;
}

static bool help(ConsoleCall *c, char *out, size_t cap) {
    if (c->argc > 2) return fail(out, cap, "Use help [name]");
    size_t n = 1;
    out[0] = '[';
    for (unsigned i = 0; i < count; i++) {
        ConsoleCommand *d = &registry[i];
        if (c->argc == 2 && strcmp(d->name, c->argv[1])) continue;
        char args[1024], desc[2048];
        if (!console_quote(args, sizeof args, d->args) || !console_quote(desc, sizeof desc, d->help))
            return fail(out, cap, "Help text too long");
        n += snprintf(out + n, cap - n, "%s{\"name\":\"%s\",\"args\":%s,\"help\":%s,\"flags\":%u,\"level\":\"%s\"}",
                      n > 1 ? "," : "", d->name, args, desc, d->flags, levels[needs(d->flags)]);
        if (n + 2 > cap) return fail(out, cap, "Too many commands. Use help NAME");
    }
    if (n == 1 && c->argc == 2) return fail(out, cap, "Unknown command");
    strcpy(out + n, "]");
    return true;
}

_Thread_local void *console_source;
typedef struct Request {
    void *source;
    void (*done)(void *, bool, const char *);
    void *user;
    const ConsoleCommand *cmd;
    char line[];
} Request;
static Request *pending[MAX_PENDING];
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static unsigned head, used;
static atomic_bool ready;

static bool batch(ConsoleCall *, char *, size_t);
static const char *parse(const char *line, const ConsoleCommand **cmd) {
    const char *p = console_spaces(line);
    size_t len = strcspn(p, " \t\r\n");
    if (!len) return "Enter a command";
    char name[96];
    if (len >= sizeof name) return "Command name too long";
    memcpy(name, p, len);
    name[len] = 0;
    *cmd = lookup(name);
    if (!*cmd) return "Unknown command. Type help";
    if ((*cmd)->fn != batch && strlen(line) >= CONSOLE_LINE) return "Command too long";
    int n = needs((*cmd)->flags);
    if (level < n) return n == 2 ? "Needs a frozen or full world" : "Needs full game ticks";
    return NULL;
}

static bool run(Cpu *cpu, const ConsoleCommand *cmd, const char *line, char *out, size_t cap) {
    const char *argv[64];
    ConsoleCall c = {cpu, 0, argv, line};
    if (cmd->fn == batch) return batch(&c, out, cap);
    char buf[CONSOLE_LINE];
    strcpy(buf, line);
    char *save;
    for (char *p = strtok_r(buf, " \t\r\n", &save); p; p = strtok_r(NULL, " \t\r\n", &save)) {
        if (c.argc == 64) return fail(out, cap, "Too many arguments");
        argv[c.argc++] = p;
        if (!strcmp(cmd->name, "lua")) break;
    }
    if (!strcmp(cmd->name, "lab.reset")) {
        extern void console_pad_release(void *);
        console_pad_release(NULL);
    }
    out[0] = 0;
    out[cap - 1] = 0;
#ifndef CONSOLE_TEST
    bool ok = cpu && (cmd->flags & CONSOLE_GAME_THREAD) ? lab_protect(cmd->fn, &c, out, cap) : cmd->fn(&c, out, cap);
#else
    bool ok = cmd->fn(&c, out, cap);
#endif
    if (!*out || strnlen(out, cap) >= cap - 1) return fail(out, cap, "Empty or oversized command result");
    return ok;
}

static bool batch(ConsoleCall *c, char *out, size_t cap) {
    // Check the entire array before the first side effect. Decode in place in a private copy.
    const char *p = console_spaces(console_spaces(c->line) + 5);
    if (*p++ != '[') return fail(out, cap, "Use batch [\"ping\",\"state\"]");
    char *lines[MAX_BATCH];
    unsigned n = 0;
    char *storage = malloc(strlen(p) + 1), *value = malloc(CONSOLE_RESULT);
    char *next = storage;
    const char *error = "Expected up to 1024 JSON strings, each under 4096 bytes";
    if (!storage || !value) { error = "Out of memory"; goto end; }
    p = console_spaces(p);
    if (*p != ']') for (;;) {
        if (n >= MAX_BATCH || !console_string(&p, next, CONSOLE_LINE)) goto end;
        lines[n++] = next;
        next += strlen(next) + 1;
        p = console_spaces(p);
        if (*p != ',') break;
        p = console_spaces(p + 1);
    }
    if (*p != ']' || *console_spaces(p + 1)) goto end;
    size_t pos = 1;
    out[0] = '[';
    for (unsigned i = 0; i < n; i++) {
        const ConsoleCommand *cmd;
        const char *why = parse(lines[i], &cmd);
        if (!why && (cmd->fn == batch || !strcmp(cmd->name, "quit") || !strcmp(cmd->name, "lab.step"))) why = "Run separately";
        bool ok = !why && run(c->cpu, cmd, lines[i], value, CONSOLE_RESULT);
        if (i) out[pos++] = ',';
        // Leave room for an error for each subsequent line, even after large results.
        size_t left = cap - pos - (n - i - 1) * 80 - 2;
        if (ok && strlen(value) + 24 < left) {
            pos += snprintf(out + pos, left, "{\"ok\":true,\"result\":%s}", value);
        } else {
            pos += sprintf(out + pos, "{\"ok\":false,\"error\":");
            if (ok || !console_quote(out + pos, left - 24, why ? why : value))
                strcpy(out + pos, "\"Batch result too large\"");
            pos += strlen(out + pos);
            out[pos++] = '}';
        }
    }
    strcpy(out + pos, "]");
    error = NULL;
end:
    free(storage);
    free(value);
    return error ? fail(out, cap, error) : true;
}

static void execute(Request *r, Cpu *cpu) {
    size_t cap = r->cmd->fn == batch ? BATCH_RESULT : CONSOLE_RESULT;
    char *out = malloc(cap);
    void *previous = console_source;
    console_source = r->source;
    bool ok = out && run(cpu, r->cmd, r->line, out, cap);
    console_source = previous;
    r->done(r->user, ok, out ? out : "Out of memory");
    free(out);
    free(r);
}

int console_submit(const char *line, void (*done)(void *, bool, const char *), void *user) {
    if (!done) return 0;
    const ConsoleCommand *cmd;
    size_t len = line ? strnlen(line, CONSOLE_BATCH + 1) : 0;
    const char *why = !line || len > CONSOLE_BATCH ? "Request too long" : parse(line, &cmd);
    if (why) { done(user, false, why); return 0; }
    Request *r = malloc(sizeof *r + len + 1);
    if (!r) { done(user, false, "Out of memory"); return 0; }
    r->source = console_source;
    r->done = done; r->user = user; r->cmd = cmd;
    memcpy(r->line, line, len + 1);
    if ((cmd->flags & CONSOLE_ANY_THREAD) && !(cmd->fn == state && level == 3 && ticks)) { execute(r, NULL); return 1; }
    pthread_mutex_lock(&lock);
    if (used == MAX_PENDING) {
        pthread_mutex_unlock(&lock);
        free(r);
        done(user, false, "Command queue full");
        return 0;
    }
    pending[(head + used++) % MAX_PENDING] = r;
    atomic_store(&ready, true);
    pthread_mutex_unlock(&lock);
    return 1;
}

void console_tick(Cpu *cpu) {
    if (level == 3) ticks++;
    console_drain(cpu);
}

void console_drain(Cpu *cpu) {
    if (!atomic_load(&ready)) return;
    pthread_mutex_lock(&lock);
    unsigned n = used;
    while (n--) {
        Request *r = pending[head];
        head = (head + 1) % MAX_PENDING;
        used--;
        pthread_mutex_unlock(&lock);
        execute(r, cpu);
        pthread_mutex_lock(&lock);
    }
    atomic_store(&ready, used != 0);
    pthread_mutex_unlock(&lock);
}

#ifndef CONSOLE_TEST
// The frame-rate hook decides whether this was a world tick inside original.
// After the scheduler joins its jobs the main thread owns the game again.
GAME_HOOK(console_frame, MAIN_BASE + 0x296adc8) {
    console_frame_original(c);
    if (!frame_rate_is_inter_frame()) console_tick(c);
}
#endif

static bool quit(ConsoleCall *c, char *out, size_t cap) {
    if (c->argc != 1) return fail(out, cap, "Use quit");
    strcpy(out, "true");
    return true;
}

// Call after the reply has left the socket. The F1 tab uses the same path.
void console_quit(void) {
#ifndef CONSOLE_TEST
    if (level == 3 && SDL_WasInit(SDL_INIT_VIDEO)) {
        SDL_Event event = {.type = SDL_EVENT_QUIT};
        if (SDL_PushEvent(&event)) return;
    }
#endif
    exit(0);
}

#ifdef _WIN32
#include <io.h>
#include <windows.h>
#else
#include <sys/stat.h>
#include <unistd.h>
#endif
static bool tail(ConsoleCall *c, char *out, size_t cap) {
    if (c->argc != 2 || strlen(c->argv[1]) > 3 || c->argv[1][strspn(c->argv[1], "0123456789")] ||
        atoi(c->argv[1]) < 1 || atoi(c->argv[1]) > 200) return fail(out, cap, "Use log.tail 1 to 200");
    int lines = atoi(c->argv[1]);
    // Reopen stderr independently. Never seek the game's stream or read a pipe.
#ifdef _WIN32
    char path[2048];
    HANDLE h = (HANDLE)_get_osfhandle(_fileno(stderr));
    DWORD n = GetFileType(h) == FILE_TYPE_DISK ? GetFinalPathNameByHandleA(h, path, sizeof path, 0) : 0;
    FILE *f = n && n < sizeof path ? fopen(path, "rb") : NULL;
#else
    struct stat st;
    FILE *f = !fstat(2, &st) && S_ISREG(st.st_mode) ? fopen("/proc/self/fd/2", "rb") : NULL;
#endif
    if (!f) return fail(out, cap, "No readable log file. Redirect stderr to a file");
    char buf[16384];
    if (fseek(f, 0, SEEK_END) || ftell(f) < 0) { fclose(f); return fail(out, cap, "Cannot seek log"); }
    long size = ftell(f);
    long len = size < (long)sizeof buf ? size : (long)sizeof buf - 1;
    fseek(f, size - len, SEEK_SET);
    size_t k = fread(buf, 1, len, f);
    fclose(f);
    buf[k] = 0;
    if (k && buf[k - 1] == '\n') k--;
    while (k && (buf[k - 1] != '\n' || --lines)) k--;
    while ((buf[k] & 0xc0) == 0x80) k++;
    return console_quote(out, cap, buf + k) || fail(out, cap, "Ask for fewer lines");
}

void console_boot(void) {
    static bool booted;
    if (booted) return;
    booted = true;
    console_register("ping", "", "Check the connection.", CONSOLE_ANY_THREAD, ping);
    console_register("help", "[name]", "Show commands and how to use them.", CONSOLE_ANY_THREAD, help);
    console_register("state", "", "Show the game phase and tick.", CONSOLE_ANY_THREAD, state);
    console_register("batch", "[\"command\", ...]", "Run a list in order. Each command keeps its own limits.", CONSOLE_GAME_THREAD, batch);
    console_register("log.tail", "N", "Read the last lines of the current log file.", CONSOLE_ANY_THREAD, tail);
    console_register("quit", "", "Close the game without saving.", CONSOLE_ANY_THREAD, quit);
#ifndef CONSOLE_TEST
    extern void console_game_boot(int);
    console_game_boot(level);
#endif
    extern void console_pad_boot(void);
    console_pad_boot();
    extern void console_bridge_boot(void);
    console_bridge_boot();
}

const char *console_spaces(const char *p) { return p + strspn(p, " \t\r\n"); }

// A log can start partway through a character, and Lua can return binary strings.
static unsigned utf8_size(const char *p) {
    unsigned char ch = *p, b = p[1];
    unsigned k = ch < 0xc2 || ch > 0xf4 ? 0 : ch < 0xe0 ? 2 : ch < 0xf0 ? 3 : 4;
    if (!k || (ch == 0xe0 && b < 0xa0) || (ch == 0xed && b >= 0xa0) ||
        (ch == 0xf0 && b < 0x90) || (ch == 0xf4 && b >= 0x90)) return 0;
    for (unsigned i = 1; i < k; i++) if ((p[i] & 0xc0) != 0x80) return 0;
    return k;
}

bool console_quote(char *dst, size_t cap, const char *src) {
    if (cap < 3) return false;
    size_t n = 0;
    dst[n++] = '"';
    for (; *src; src++) {
        unsigned char b = *src;
        if (b >= 128) {
            unsigned k = utf8_size(src);
            if (n + (k ? k : 6) + 2 > cap) return false;
            if (k) {
                memcpy(dst+n, src, k);
                n += k;
                src += k-1;
            } else {
                memcpy(dst+n, "\\ufffd", 6);
                n += 6;
            }
            continue;
        }
        size_t need = b < 32 ? 6 : b == '"' || b == '\\' ? 2 : 1;
        if (n + need + 2 > cap) return false;
        if (need == 6) n += sprintf(dst + n, "\\u%04x", b);
        else {
            if (need == 2) dst[n++] = '\\';
            dst[n++] = b;
        }
    }
    dst[n++] = '"';
    dst[n] = 0;
    return true;
}

static int hex4(const char **p) {
    int v = 0;
    for (int i = 0; i < 4; i++) {
        int b = *(*p)++;
        if (b >= '0' && b <= '9') v = v * 16 + b - '0';
        else if ((b | 32) >= 'a' && (b | 32) <= 'f') v = v * 16 + (b | 32) - 'a' + 10;
        else return -1;
    }
    return v;
}

bool console_string(const char **src, char *dst, size_t cap) {
    const char *p = *src;
    if (*p++ != '"') return false;
    size_t n = 0;
    while (*p != '"') {
        unsigned char ch = *p++;
        if (ch < 32 || n + 1 >= cap) return false;
        if (ch >= 128) {
            unsigned k = utf8_size(p-1);
            if (!k || n + k >= cap) return false;
            memcpy(dst+n, p-1, k);
            n += k;
            p += k-1;
            continue;
        }
        if (ch != '\\') { dst[n++] = ch; continue; }
        if (*p == 'u') {
            p++;
            int v = hex4(&p);
            if (v >= 0xd800 && v <= 0xdbff) {
                if (*p++ != '\\' || *p++ != 'u') return false;
                int lo = hex4(&p);
                if (lo < 0xdc00 || lo > 0xdfff) return false;
                v = 0x10000 + ((v - 0xd800) << 10) + lo - 0xdc00;
            }
            if (v <= 0 || (v >= 0xdc00 && v <= 0xdfff)) return false;
            int k = v < 128 ? 1 : v < 2048 ? 2 : v < 65536 ? 3 : 4;
            if (n + k >= cap) return false;
            for (int i = k - 1; i > 0; i--, v >>= 6) dst[n + i] = 128 | (v & 63);
            dst[n] = v | (k == 1 ? 0 : k == 2 ? 192 : k == 3 ? 224 : 240);
            n += k;
        } else {
            const char *esc = "\"\\/bfnrt";
            const char *q = *p ? strchr(esc, *p++) : NULL;
            if (!q) return false;
            dst[n++] = "\"\\/\b\f\n\r\t"[q - esc];
        }
    }
    dst[n] = 0;
    *src = p + 1;
    return true;
}
