// The settings registry (settings_api.h): the tabs and entries of the game's settings screen, from Ceus and from mods.
//
// Values Ceus keeps are saved in mod-settings.ini next to ceus.ini, "<id> = <value>" lines: a toggle as on / off, a
// choice by its text (a mod may reorder its choices), a slider as a number. Lines nobody asked for are kept as they are,
// so a mod switched off for a while finds its values again. CEUS_MOD_SETTINGS=<path>: another file (tests).
//
// g_lock guards the lists and is never held during a callback: a call copies what it needs (Ref), unlocks, then calls
// (a callback may use the API itself). g_save_lock keeps two saves apart and is taken before g_lock.
//
// What a change leaves to do (settings.h SETTINGS_LATER_*: the files, the draw distance's memory scan, the button icons)
// is done by a worker thread once the changes pause for half a second, so nothing here waits for the disk.
#include "settings_api.h"

#include <errno.h>
#include <math.h>
#include <pthread.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#ifdef _WIN32
#include <windows.h>
#endif

#include "rt.h"
#include "settings.h"

#define ID_MAX 96  // (with the end: CeusSettingInfo.id)
#define CONFIRM_S 5.0
#define LATER_S 0.5
#define SETTING_V1_SIZE (offsetof(CeusSetting, user) + sizeof(void *))

typedef struct { char id[ID_MAX], *title; int order; bool implied; } Tab;  // implied: made by an entry, gone with its last one
typedef struct {
    CeusSetting s;                 // (its strings: this entry's own copies)
    char id[ID_MAX], tab[ID_MAX];
    double value, start;           // start: the value when added (restart_pending)
    char key_val[64], pad_val[32]; // KEY: current binding (when !s.get_key)
    char key_def[64], pad_def[32]; // KEY: canonical defaults
    char key_start[64], pad_start[32];
    bool held;                     // KEY: currently pressed
} Entry;
typedef struct {
    CeusSetting s;
    char id[ID_MAX];
    double value, start;
    char key_val[64], pad_val[32];
    char key_def[64], pad_def[32];
    char key_start[64], pad_start[32];
} Ref;  // an entry as copied out of the lock: no strings but id/keys

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER, g_save_lock = PTHREAD_MUTEX_INITIALIZER;
static Tab *g_tabs;
static Entry **g_entries;
static int g_ntabs, g_nentries;
static _Atomic uint32_t g_generation = 1;
static char g_armed[ID_MAX];  // the CONFIRM action pressed once, until g_armed_until
static double g_armed_until;

// Key capture & live key state (guarded by g_lock)
static char g_cap_id[ID_MAX];
static double g_cap_deadline;
static int g_cap_res_kind, g_cap_res_serial;
static char g_cap_res_id[ID_MAX], g_cap_res_conflict[128];
static bool g_key_suppressed;
static bool g_down_sc[512], g_down_mouse[5], g_down_pad[28];
static bool g_suppress_sc[512], g_suppress_mouse[5], g_suppress_pad[28];
static bool g_consumed_sc[512], g_consumed_mouse[5], g_consumed_pad[28];

static void key_capture_check_timeout_locked(void);
static void key_format_value(const char *id, const char *key, const char *pad, char *out, size_t cap);
static bool key_canon_kb(const char *in, char *out, size_t cap);
static bool key_canon_pad(const char *in, char *out, size_t cap);
static void key_load(Entry *e);
static void key_store(const Entry *e);
static int key_reset_entry(const Ref *r);

void ceus_cheats_save(void);          // runtime/ceus_cheats.c
void launcher_prompts_refresh(void);  // runtime/ui/launcher.mm

int ceus_settings_api_version(void) { return CEUS_SETTINGS_API_VERSION; }
uint32_t ceus_settings_generation(void) { return g_generation; }

static double now_s(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + (double)t.tv_nsec * 1e-9;
}

static int fail(int code, const char *id, const char *why) {
    LOG("[settings] \"%.95s\": %s\n", id ? id : "(no id)", why);
    return code;
}

// ------------------------------------------------------------------ text
static bool id_ok(const char *s) {
    if (!s || !*s || strlen(s) >= ID_MAX) return false;
    for (; *s; s++)
        if (!((*s >= 'a' && *s <= 'z') || (*s >= 'A' && *s <= 'Z') || (*s >= '0' && *s <= '9') || strchr("_-.", *s))) return false;
    return true;
}

// Bytes of the UTF-8 character at p, 0: not one
static int utf8_len(const unsigned char *p) {
    int n = *p < 0x80 ? 1 : *p >= 0xc2 && *p <= 0xdf ? 2 : *p >= 0xe0 && *p <= 0xef ? 3 : *p >= 0xf0 && *p <= 0xf4 ? 4 : 0;
    for (int i = 1; i < n; i++) if ((p[i] & 0xc0) != 0x80) return 0;
    if ((*p == 0xe0 && p[1] < 0xa0) || (*p == 0xed && p[1] > 0x9f) || (*p == 0xf0 && p[1] < 0x90) || (*p == 0xf4 && p[1] > 0x8f)) return 0;
    return n;
}

// A copy that is safe to show and to save: bad UTF-8 becomes '?', control characters a space (lines: keep \n)
static char *text_dup(const char *s, bool lines) {
    char *out = strdup(s ? s : "");
    for (unsigned char *p = (unsigned char *)out; p && *p;) {
        int n = utf8_len(p);
        if (!n) *p = '?', n = 1;
        else if (*p < 0x20 && !(lines && *p == '\n')) *p = ' ';
        p += n;
    }
    return out;
}

static void text_copy(char *out, size_t cap, const char *s) {  // cut between characters
    size_t k = 0;
    for (s = s ? s : ""; *s;) {
        int n = utf8_len((const unsigned char *)s);
        if (!n) n = 1;
        if (k + (size_t)n >= cap) break;
        memcpy(out + k, s, (size_t)n);
        k += (size_t)n, s += n;
    }
    if (cap) out[k] = 0;
}

// The one conversion a slider's format may have (the value is its only argument); 0: not a usable format
static char format_kind(const char *f) {
    char kind = 0;
    for (; *f; f++) {
        if (*f != '%') continue;
        if (*++f == '%') continue;
        if (kind) return 0;
        f += strspn(f, "-+ #0");
        for (int i = 0; i < 2 && *f >= '0' && *f <= '9'; i++) f++;
        if (*f == '.') { f++; if (*f >= '0' && *f <= '9') f++; }
        if (!*f || !strchr("dfFgGeE", *f)) return 0;
        kind = *f;
    }
    return kind;
}

// ------------------------------------------------------------------ the saved values (g_lock held, but store_save)
static char **g_lines;
static int g_nlines;
static bool g_loaded, g_unreadable, g_dirty;
static char g_path[1100];

static void store_path(void) {
    const char *e = getenv("CEUS_MOD_SETTINGS"), *ini = getenv("CEUS_SETTINGS");
    if (e && *e) { snprintf(g_path, sizeof g_path, "%s", e); return; }
    // (test runs with a ceus.ini of their own never touch the player's file here either)
    size_t dir = 0;
    for (size_t i = 0; ini && ini[i]; i++) if (ini[i] == '/' || ini[i] == '\\') dir = i + 1;
    snprintf(g_path, sizeof g_path, "%.*smod-settings.ini", (int)(dir < 1000 ? dir : 0), ini ? ini : "");
}

static bool line_add(const char *s, size_t n) {
    char **l = realloc(g_lines, (size_t)(g_nlines + 1) * sizeof *l);
    if (!l) return false;
    g_lines = l;
    char *c = malloc(n + 1);
    if (!c) return false;
    memcpy(c, s, n);
    c[n] = 0;
    g_lines[g_nlines++] = c;
    return true;
}

static void store_load(void) {
    if (g_loaded) return;
    g_loaded = true;
    store_path();
    FILE *f = fopen(g_path, "rb");
    if (!f) {
        // (there but not readable: never written over, or every other mod's values would be lost)
        if (errno != ENOENT) g_unreadable = true, LOG("[settings] cannot read %s: mod settings are not saved this time\n", g_path);
        else {
            static const char head[] = "# Mod settings (edited from the game's settings screen)";
            line_add(head, sizeof head - 1);
        }
        return;
    }
    char *text = NULL, buf[4096];
    size_t len = 0, n;
    bool ok = true;
    while (ok && (n = fread(buf, 1, sizeof buf, f)) > 0) {
        char *t = realloc(text, len + n);
        if (!t) { ok = false; break; }
        text = t;
        memcpy(text + len, buf, n);
        len += n;
    }
    ok = ok && !ferror(f);
    fclose(f);
    for (size_t at = 0; ok && at < len;) {
        const char *nl = memchr(text + at, '\n', len - at);
        size_t end = nl ? (size_t)(nl - text) : len, k = end - at;
        if (k && text[at + k - 1] == '\r') k--;
        ok = line_add(text + at, k);
        at = end + 1;
    }
    free(text);
    if (!ok) g_unreadable = true, LOG("[settings] cannot read %s: mod settings are not saved this time\n", g_path);
}

static int store_line(const char *id, const char **value) {  // the last one counts, as in ceus.ini
    size_t n = strlen(id);
    for (int i = g_nlines - 1; i >= 0; i--) {
        const char *p = g_lines[i] + strspn(g_lines[i], " \t");
        if (strncmp(p, id, n)) continue;
        p += n, p += strspn(p, " \t");
        if (*p != '=') continue;
        p++;
        if (value) *value = p + strspn(p, " \t");
        return i;
    }
    return -1;
}

static void store_put(const char *id, const char *value) {
    size_t n = strlen(id) + strlen(value) + 4;
    char *l = malloc(n);
    if (!l) return;
    snprintf(l, n, "%s = %s", id, value);
    int i = store_line(id, NULL);
    if (i >= 0) free(g_lines[i]), g_lines[i] = l;
    else { line_add(l, n - 1); free(l); }
    g_dirty = true;
}

// Written beside the file, then moved over it: a crash leaves the old file or the new one, never half of one
static void store_save(void) {
    pthread_mutex_lock(&g_save_lock);
    pthread_mutex_lock(&g_lock);
    char *text = NULL, tmp[sizeof g_path + 8];
    size_t len = 0;
    if (g_dirty && !g_unreadable) {
        for (int i = 0; i < g_nlines; i++) len += strlen(g_lines[i]) + 1;
        text = malloc(len + 1);
        if (text) {
            char *p = text;
            for (int i = 0; i < g_nlines; i++) {
                size_t n = strlen(g_lines[i]);
                memcpy(p, g_lines[i], n), p[n] = '\n', p += n + 1;
            }
            g_dirty = false;
        }
    }
    snprintf(tmp, sizeof tmp, "%s.tmp", g_path);
    pthread_mutex_unlock(&g_lock);
    if (text) {
        FILE *f = fopen(tmp, "wb");
        bool ok = f && fwrite(text, 1, len, f) == len && fflush(f) == 0 && fsync(fileno(f)) == 0;
        if (f) ok &= fclose(f) == 0;
#ifdef _WIN32
        ok = ok && MoveFileExA(tmp, g_path, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
#else
        ok = ok && rename(tmp, g_path) == 0;
#endif
        if (!ok) {
            if (f) remove(tmp);
            LOG("[settings] cannot write %s\n", g_path);
            pthread_mutex_lock(&g_lock);
            g_dirty = true;  // (tried again with the next save, at the latest when Ceus closes)
            pthread_mutex_unlock(&g_lock);
        }
        free(text);
    }
    pthread_mutex_unlock(&g_save_lock);
}

// ------------------------------------------------------------------ after a change: the worker
// g_later_lock guards the flags and the time. g_work_lock is held from taking the save flags until the files are
// written, so whoever gets it finds every earlier change either written or still flagged. A flag is cleared before its
// work: a change meanwhile sets it again. Order: g_work_lock, g_save_lock, g_lock; g_later_lock is taken last, alone.
#define SAVES (SETTINGS_LATER_INI | SETTINGS_LATER_MODS | SETTINGS_LATER_CHEATS)
static pthread_mutex_t g_later_lock = PTHREAD_MUTEX_INITIALIZER, g_work_lock = PTHREAD_MUTEX_INITIALIZER,
                       g_scan_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_later_cond = PTHREAD_COND_INITIALIZER;
static unsigned g_later;
static double g_later_due;
static _Atomic bool g_game_runs;  // its memory is there to scan

static unsigned work(unsigned which) {  // takes the flags of `which`, writes the files they name; the flags taken
    pthread_mutex_lock(&g_work_lock);
    pthread_mutex_lock(&g_later_lock);
    unsigned w = g_later & which;
    g_later &= ~which;
    pthread_mutex_unlock(&g_later_lock);
    if (w & SETTINGS_LATER_INI) settings_save();
    if (w & SETTINGS_LATER_CHEATS) ceus_cheats_save();
    store_save();  // (only if something changed, or the last try failed)
    pthread_mutex_unlock(&g_work_lock);
    return w;
}

static bool scan_stop(void) { return !g_game_runs; }

static void *later_main(void *arg) {
    bool picture = false;  // a picture setting waits (settings.h)
    for (;;) {
        pthread_mutex_lock(&g_later_lock);
        while (!g_later && !picture) pthread_cond_wait(&g_later_cond, &g_later_lock);
        bool due = g_later && now_s() >= g_later_due;
        pthread_mutex_unlock(&g_later_lock);
        picture = settings_picture_apply(false);
        if (!due) { usleep(20000); continue; }  // (only while changes are coming in, or a menu's picture is waited for)
        unsigned w = work(~0u);
        if (w & SETTINGS_LATER_PROMPTS) launcher_prompts_refresh();  // (after the save: its tool reads ceus.ini)
        if (w & SETTINGS_LATER_DRAW) {
            pthread_mutex_lock(&g_scan_lock);
            if (g_game_runs) ceus_draw_distance_apply_live(scan_stop);  // (else the game reads the new values with its files)
            pthread_mutex_unlock(&g_scan_lock);
        }
    }
    return NULL;
}

void settings_later(unsigned what) {
    static bool started;
    pthread_mutex_lock(&g_later_lock);
    g_later |= what;
    g_later_due = now_s() + LATER_S;
    if (!started) {
        pthread_t t;
        started = pthread_create(&t, NULL, later_main, NULL) == 0;
        if (started) pthread_detach(t), atexit(settings_finish);
    }
    bool ok = started;
    pthread_cond_signal(&g_later_cond);
    pthread_mutex_unlock(&g_later_lock);
    if (!ok) settings_picture_apply(true), work(SAVES);  // (no thread to be had: the files at least)
}

void ceus_settings_flush(void) {
    pthread_mutex_lock(&g_later_lock);
    g_later_due = 0;
    pthread_mutex_unlock(&g_later_lock);
}

void settings_finish(void) { work(SAVES); }

void settings_game_runs(bool on) {
    g_game_runs = on;
    if (on) return;
    pthread_mutex_lock(&g_scan_lock);  // (a scan under way sees the flag and stops)
    pthread_mutex_unlock(&g_scan_lock);
    settings_picture_apply(true);  // (no menu any more)
    settings_finish();
}

// ------------------------------------------------------------------ values
static double value_fix(const CeusSetting *s, double v) {  // into range; NaN: the default
    if (isnan(v)) v = isnan(s->default_value) ? s->min : s->default_value;
    switch (s->type) {
    case CEUS_SETTING_TOGGLE: return v != 0;
    case CEUS_SETTING_CHOICE: v = floor(v + 0.5); return v < 0 ? 0 : v > s->choice_count - 1 ? s->choice_count - 1 : v;
    case CEUS_SETTING_SLIDER: return v < s->min ? s->min : v > s->max ? s->max : v;
    default: return 0;
    }
}

static bool same(const CeusSetting *s, double a, double b) {  // (a slider kept in a float reads back a little off)
    return fabs(a - b) <= (s->type == CEUS_SETTING_SLIDER ? (s->max - s->min) * 1e-7 : 0);
}

static const char *choice_saved(const CeusSetting *s, int i) { return s->choice_keys ? s->choice_keys[i] : s->choices[i]; }

static double value_parse(const CeusSetting *s, const char *t) {
    char *end;
    switch (s->type) {
    case CEUS_SETTING_TOGGLE:
        return !strcmp(t, "on") || !strcmp(t, "1") || !strcmp(t, "true") ? 1 :
               !strcmp(t, "off") || !strcmp(t, "0") || !strcmp(t, "false") ? 0 : NAN;
    case CEUS_SETTING_CHOICE:
        for (int i = 0; i < s->choice_count; i++) {
            const char *c = choice_saved(s, i);
            if (!strcmp(t, c + strspn(c, " \t"))) return i;  // (the line's own spaces are gone too)
        }
        return NAN;  // (a choice the mod no longer has: the default, and the line stays until the player picks)
    default: {
        double v = strtod(t, &end);
        return end == t ? NAN : v;
    }
    }
}

static void value_store(const Entry *e) {
    char b[64];
    if (e->s.type == CEUS_SETTING_CHOICE) { store_put(e->id, choice_saved(&e->s, (int)e->value)); return; }
    if (e->s.type == CEUS_SETTING_TOGGLE) snprintf(b, sizeof b, "%s", e->value ? "on" : "off");
    else snprintf(b, sizeof b, "%.10g", e->value);
    store_put(e->id, b);
}

static double value_loaded(const Entry *e) {
    const char *t;
    store_load();
    return value_fix(&e->s, store_line(e->id, &t) >= 0 ? value_parse(&e->s, t) : NAN);
}

static void value_text(const CeusSetting *s, const char *id, double v, char *out, size_t cap) {  // (g_lock held)
    char b[256];
    out[0] = 0;
    switch (s->type) {
    case CEUS_SETTING_TOGGLE: text_copy(out, cap, v ? UI_TR("On", "Ligado") : UI_TR("Off", "Desligado")); break;
    case CEUS_SETTING_CHOICE: text_copy(out, cap, s->choices[(int)v]); break;
    case CEUS_SETTING_SLIDER:
        if (s->min_text && same(s, v, s->min)) { text_copy(out, cap, s->min_text); break; }
        if (format_kind(s->format) == 'd') snprintf(b, sizeof b, s->format, (int)lround(v));
        else snprintf(b, sizeof b, s->format, v);
        text_copy(out, cap, b);
        break;
    case CEUS_SETTING_KEY: break;  // formatted via key_format_value in ceus_settings_info
    default: if (!strcmp(id, g_armed) && now_s() < g_armed_until) text_copy(out, cap, UI_TR("Press again", "Aperte de novo"));
    }
}

// ------------------------------------------------------------------ the lists (g_lock held)
static int find(const char *id) {
    for (int i = 0; id && i < g_nentries; i++) if (!strcmp(g_entries[i]->id, id)) return i;
    return -1;
}
static int find_tab(const char *id) {
    for (int i = 0; id && i < g_ntabs; i++) if (!strcmp(g_tabs[i].id, id)) return i;
    return -1;
}

static int tab_place(Tab t) {  // after the last one with the same order or a lower one
    Tab *n = realloc(g_tabs, (size_t)(g_ntabs + 1) * sizeof *n);
    if (!n) return -1;
    g_tabs = n;
    int at = g_ntabs++;
    while (at > 0 && g_tabs[at - 1].order > t.order) g_tabs[at] = g_tabs[at - 1], at--;
    g_tabs[at] = t;
    return at;
}
static Tab tab_take(int i) {
    Tab t = g_tabs[i];
    memmove(&g_tabs[i], &g_tabs[i + 1], (size_t)(--g_ntabs - i) * sizeof t);
    return t;
}

static int tab_new(const char *id, const char *title, bool implied) {
    Tab t = {.implied = implied};
    snprintf(t.id, sizeof t.id, "%s", id);
    t.title = text_dup(title && *title ? title : id, false);
    if (!t.title) return -1;
    if (!title || !*title) {  // "my_mod" -> "My mod"
        for (char *p = t.title; *p; p++) if (strchr("_-.", *p)) *p = ' ';
        if (t.title[0] >= 'a' && t.title[0] <= 'z') t.title[0] -= 32;
    }
    int at = tab_place(t);
    if (at < 0) free(t.title);
    return at;
}

static void texts_free(char **t, int n) {
    for (int i = 0; t && i < n; i++) free(t[i]);
    free(t);
}
static char **texts_dup(const char *const *t, int n) {
    char **out = calloc((size_t)n, sizeof *out);
    for (int i = 0; out && i < n; i++)
        if (!(out[i] = text_dup(t[i], false))) { texts_free(out, n); return NULL; }
    return out;
}

static void entry_free(Entry *e) {
    if (!e) return;
    free((char *)e->s.label), free((char *)e->s.description), free((char *)e->s.format), free((char *)e->s.min_text);
    texts_free((char **)e->s.choices, e->s.choice_count), texts_free((char **)e->s.choice_keys, e->s.choice_count);
    free(e);
}

static void entry_remove(int i) {
    Entry *e = g_entries[i];
    if (g_cap_id[0] && !strcmp(g_cap_id, e->id)) g_cap_id[0] = 0;
    memmove(&g_entries[i], &g_entries[i + 1], (size_t)(--g_nentries - i) * sizeof e);
    int t = find_tab(e->tab), left = 0;
    for (int k = 0; k < g_nentries; k++) left += !strcmp(g_entries[k]->tab, e->tab);
    if (t >= 0 && !left && g_tabs[t].implied) free(tab_take(t).title);
    entry_free(e);
}

static void ref_of(const Entry *e, Ref *r) {
    r->s = e->s;
    r->s.label = r->s.description = r->s.format = r->s.min_text = NULL;
    r->s.choices = r->s.choice_keys = NULL;
    r->s.default_key = r->s.default_pad = NULL;
    memcpy(r->id, e->id, sizeof r->id);
    r->value = e->value, r->start = e->start;
    memcpy(r->key_val, e->key_val, sizeof r->key_val);
    memcpy(r->pad_val, e->pad_val, sizeof r->pad_val);
    memcpy(r->key_def, e->key_def, sizeof r->key_def);
    memcpy(r->pad_def, e->pad_def, sizeof r->pad_def);
    memcpy(r->key_start, e->key_start, sizeof r->key_start);
    memcpy(r->pad_start, e->pad_start, sizeof r->pad_start);
}
static bool ref_get(const char *id, Ref *r) {  // (takes the lock)
    pthread_mutex_lock(&g_lock);
    int i = find(id);
    if (i >= 0) ref_of(g_entries[i], r);
    pthread_mutex_unlock(&g_lock);
    return i >= 0;
}
static double ref_value(const Ref *r) { return r->s.get ? value_fix(&r->s, r->s.get(r->s.user)) : r->value; }

// ------------------------------------------------------------------ adding
static const char *choices_bad(const char *const *choices, const char *const *keys, int n, bool saved) {
    if (!choices || n < 1) return "a choice needs choices and choice_count";
    for (int i = 0; i < n; i++) if (!choices[i] || (keys && !keys[i])) return "a choice is NULL";
    const char *const *k = keys ? keys : choices;
    for (int i = 0; saved && i < n; i++)  // (the text is what is saved)
        for (int j = 0; j < i; j++) if (!strcmp(k[i], k[j])) return "two choices have the same text";
    return NULL;
}

int ceus_settings_add(const CeusSetting *in) {
    if (!in || in->size < SETTING_V1_SIZE) return fail(CEUS_SETTINGS_ERR_ARGUMENT, NULL, "size must be sizeof(CeusSetting)");
    CeusSetting s = {0};
    memcpy(&s, in, in->size < sizeof s ? in->size : sizeof s);  // (a newer mod's extra fields: left out)
    if (!id_ok(s.id)) return fail(CEUS_SETTINGS_ERR_ID, s.id, "not a valid id: 1 to 95 letters, digits, _ - .");
    char tab[ID_MAX];
    if (s.tab && *s.tab && !id_ok(s.tab)) return fail(CEUS_SETTINGS_ERR_ID, s.id, "its tab is not a valid id");
    if (s.tab && *s.tab) snprintf(tab, sizeof tab, "%s", s.tab);
    else {
        size_t n = strcspn(s.id, ".");
        snprintf(tab, sizeof tab, "%.*s", (int)(n ? n : strlen(s.id)), s.id);
    }
    const char *why = NULL;
    int err_code = CEUS_SETTINGS_ERR_ARGUMENT;
    char key_def[64] = "", pad_def[32] = "";
    if (s.type < CEUS_SETTING_TOGGLE || s.type > CEUS_SETTING_KEY) why = "unknown type";
    else if (s.type == CEUS_SETTING_KEY) {
        if (!s.get_key != !s.set_key) why = "get_key and set_key go together";
        else if (!key_canon_kb(s.default_key, key_def, sizeof key_def)) why = "unknown default_key";
        else if (!key_canon_pad(s.default_pad, pad_def, sizeof pad_def)) why = "unknown default_pad";
        else if ((s.flags & CEUS_KEY_NO_PAD) && pad_def[0]) why = "default_pad set with CEUS_KEY_NO_PAD";
        else if (!s.get_key && ((key_def[0] && ceus_settings_key_is_reserved(key_def)) ||
                                (pad_def[0] && ceus_settings_key_is_reserved(pad_def)))) {
            why = "reserved default key or button";
            err_code = CEUS_SETTINGS_ERR_RESERVED;
        }
    } else if (s.type != CEUS_SETTING_ACTION && !s.get != !s.set) why = "get and set go together";
    else if (s.type == CEUS_SETTING_ACTION && !s.on_change) why = "an action needs on_change";
    else if (s.type == CEUS_SETTING_CHOICE) why = choices_bad(s.choices, s.choice_keys, s.choice_count, !s.get);
    else if (s.type == CEUS_SETTING_SLIDER) {
        if (!isfinite(s.min) || !isfinite(s.max) || !(s.min < s.max) || !isfinite(s.step) || s.step < 0) why = "a slider needs min < max and step >= 0";
        else if (s.format && !format_kind(s.format)) why = "format needs exactly one of %d %f %g %e";
    }
    if (why) return fail(err_code, s.id, why);
    if (s.type == CEUS_SETTING_ACTION || s.type == CEUS_SETTING_KEY) s.get = NULL, s.set = NULL;
    if (s.type != CEUS_SETTING_KEY) s.default_key = s.default_pad = NULL, s.on_key = NULL, s.get_key = NULL, s.set_key = NULL;
    if (s.type != CEUS_SETTING_CHOICE) s.choices = s.choice_keys = NULL, s.choice_count = 0;
    if (s.type == CEUS_SETTING_SLIDER && s.step == 0) {  // about 20 steps, each 1, 2 or 5 times a power of ten
        double raw = (s.max - s.min) / 20, p = pow(10, floor(log10(raw))), m = raw / p;
        s.step = (m < 1.5 ? 1 : m < 3.5 ? 2 : m < 7.5 ? 5 : 10) * p;
    }
    double def = value_fix(&s, s.default_value);
    if (s.type != CEUS_SETTING_ACTION && s.type != CEUS_SETTING_KEY && !same(&s, def, s.default_value))
        LOG("[settings] \"%s\": its default is out of range\n", s.id);
    s.default_value = def;

    Entry *e = calloc(1, sizeof *e);
    if (!e) return CEUS_SETTINGS_ERR_MEMORY;
    e->s = s;
    snprintf(e->id, sizeof e->id, "%s", s.id);
    snprintf(e->tab, sizeof e->tab, "%s", tab);
    e->s.id = e->s.tab = e->s.default_key = e->s.default_pad = NULL;
    snprintf(e->key_def, sizeof e->key_def, "%s", key_def);
    snprintf(e->pad_def, sizeof e->pad_def, "%s", pad_def);
    e->s.label = text_dup(s.label && *s.label ? s.label : s.id, false);
    e->s.description = text_dup(s.description, true);
    e->s.format = text_dup(s.format ? s.format : "%g", false);
    e->s.min_text = s.min_text ? text_dup(s.min_text, false) : NULL;
    e->s.choices = s.choices ? (const char *const *)texts_dup(s.choices, s.choice_count) : NULL;
    e->s.choice_keys = s.choice_keys ? (const char *const *)texts_dup(s.choice_keys, s.choice_count) : NULL;
    int r = CEUS_SETTINGS_OK;
    if (!e->s.label || !e->s.description || !e->s.format || (s.min_text && !e->s.min_text) || (s.choices && !e->s.choices) ||
        (s.choice_keys && !e->s.choice_keys))
        r = CEUS_SETTINGS_ERR_MEMORY;
    // (before the lock, as every callback)
    if (!r && s.get && (s.flags & CEUS_SETTING_RESTART)) e->start = value_fix(&s, s.get(s.user));
    if (!r && s.type == CEUS_SETTING_KEY && s.get_key && (s.flags & CEUS_SETTING_RESTART))
        s.get_key(e->key_start, (int)sizeof e->key_start, e->pad_start, (int)sizeof e->pad_start, s.user);

    pthread_mutex_lock(&g_lock);
    if (!r && find(e->id) >= 0) r = CEUS_SETTINGS_ERR_EXISTS;
    if (!r) {
        Entry **l = realloc(g_entries, (size_t)(g_nentries + 1) * sizeof *l);
        if (l) g_entries = l;
        if (!l || (find_tab(tab) < 0 && tab_new(tab, NULL, true) < 0)) r = CEUS_SETTINGS_ERR_MEMORY;
    }
    if (!r) {
        if (s.type == CEUS_SETTING_KEY) {
            if (!s.get_key) {
                key_load(e);
                memcpy(e->key_start, e->key_val, sizeof e->key_start);
                memcpy(e->pad_start, e->pad_val, sizeof e->pad_start);
            }
        } else if (!s.get && s.type != CEUS_SETTING_ACTION) e->value = e->start = value_loaded(e);
        int at = g_nentries++;
        while (at > 0 && g_entries[at - 1]->s.order > s.order) g_entries[at] = g_entries[at - 1], at--;
        g_entries[at] = e;
        g_generation++;
    }
    pthread_mutex_unlock(&g_lock);
    if (r) entry_free(e);
    return r == CEUS_SETTINGS_ERR_EXISTS ? fail(r, s.id, "there is an entry with that id already") : r;
}

int ceus_settings_add_tab(const char *id, const char *title) {
    if (!id_ok(id)) return fail(CEUS_SETTINGS_ERR_ID, id, "not a valid tab id: 1 to 95 letters, digits, _ - .");
    int r = CEUS_SETTINGS_OK;
    pthread_mutex_lock(&g_lock);
    int i = find_tab(id);
    if (i >= 0 && !g_tabs[i].implied) r = CEUS_SETTINGS_ERR_EXISTS;
    else if (i >= 0) {  // (an entry came first and made it: now it gets its title)
        char *t = title && *title ? text_dup(title, false) : NULL;
        if (t) free(g_tabs[i].title), g_tabs[i].title = t;
        g_tabs[i].implied = false;
    } else if (tab_new(id, title, false) < 0) r = CEUS_SETTINGS_ERR_MEMORY;
    if (!r) g_generation++;
    pthread_mutex_unlock(&g_lock);
    return r == CEUS_SETTINGS_ERR_EXISTS ? fail(r, id, "there is a tab with that id already") : r;
}

int ceus_settings_tab_order(const char *tab, int order) {
    pthread_mutex_lock(&g_lock);
    int i = find_tab(tab);
    if (i >= 0 && g_tabs[i].order != order) {
        Tab t = tab_take(i);
        t.order = order;
        tab_place(t);  // (it had room for this many already)
        g_generation++;
    }
    pthread_mutex_unlock(&g_lock);
    return i >= 0 ? CEUS_SETTINGS_OK : CEUS_SETTINGS_ERR_UNKNOWN;
}

int ceus_settings_set_choices(const char *id, const char *const *choices, const char *const *keys, int n) {
    Ref ref;
    if (!ref_get(id, &ref)) return CEUS_SETTINGS_ERR_UNKNOWN;
    const char *why = ref.s.type != CEUS_SETTING_CHOICE ? "not a choice" : choices_bad(choices, keys, n, !ref.s.get);
    if (why) return fail(CEUS_SETTINGS_ERR_ARGUMENT, id, why);
    char **c = texts_dup(choices, n), **k = keys ? texts_dup(keys, n) : NULL;
    if (!c || (keys && !k)) { texts_free(c, n), texts_free(k, n); return CEUS_SETTINGS_ERR_MEMORY; }
    pthread_mutex_lock(&g_lock);
    int i = find(id);
    if (i >= 0 && g_entries[i]->s.type == CEUS_SETTING_CHOICE) {
        Entry *e = g_entries[i];
        texts_free((char **)e->s.choices, e->s.choice_count), texts_free((char **)e->s.choice_keys, e->s.choice_count);
        e->s.choices = (const char *const *)c, e->s.choice_keys = (const char *const *)k, e->s.choice_count = n;
        c = k = NULL;
        e->s.default_value = value_fix(&e->s, e->s.default_value);
        if (!e->s.get) e->value = value_loaded(e);  // (the saved text's place in the new list)
        g_generation++;
    } else i = -1;
    pthread_mutex_unlock(&g_lock);
    texts_free(c, n), texts_free(k, n);
    return i >= 0 ? CEUS_SETTINGS_OK : CEUS_SETTINGS_ERR_UNKNOWN;
}

int ceus_settings_remove(const char *id) {
    pthread_mutex_lock(&g_lock);
    int i = find(id);
    if (i >= 0) entry_remove(i), g_generation++;
    pthread_mutex_unlock(&g_lock);
    return i >= 0 ? CEUS_SETTINGS_OK : CEUS_SETTINGS_ERR_UNKNOWN;
}

static bool owned(const char *id, const char *prefix, size_t n) { return !strncmp(id, prefix, n) && (!id[n] || id[n] == '.'); }
int ceus_settings_remove_all(const char *prefix) {
    if (!id_ok(prefix)) return CEUS_SETTINGS_ERR_ID;
    size_t n = strlen(prefix);
    int removed = 0;
    pthread_mutex_lock(&g_lock);
    for (int i = g_nentries - 1; i >= 0; i--) if (owned(g_entries[i]->id, prefix, n)) entry_remove(i), removed++;
    for (int i = g_ntabs - 1; i >= 0; i--) {
        if (!owned(g_tabs[i].id, prefix, n)) continue;
        int others = 0;  // (someone else's entries on that tab stay, and so does the tab until they go)
        for (int k = 0; k < g_nentries; k++) others += !strcmp(g_entries[k]->tab, g_tabs[i].id);
        if (others) g_tabs[i].implied = true;
        else free(tab_take(i).title), removed++;
    }
    if (removed) g_generation++;
    pthread_mutex_unlock(&g_lock);
    return removed ? CEUS_SETTINGS_OK : CEUS_SETTINGS_ERR_UNKNOWN;
}

// ------------------------------------------------------------------ reading and changing
double ceus_settings_get(const char *id) {
    Ref r;
    if (!ref_get(id, &r)) return 0;
    return r.s.type == CEUS_SETTING_KEY ? (ceus_settings_key_held(id) ? 1.0 : 0.0) : ref_value(&r);
}

static int apply(const Ref *r, double v) {
    if (r->s.type == CEUS_SETTING_ACTION || r->s.type == CEUS_SETTING_KEY || isnan(v)) return CEUS_SETTINGS_ERR_ARGUMENT;
    v = value_fix(&r->s, v);
    if (same(&r->s, v, ref_value(r))) return CEUS_SETTINGS_UNCHANGED;
    if (r->s.set) r->s.set(v, r->s.user);
    else {
        pthread_mutex_lock(&g_lock);
        int i = find(r->id);
        if (i >= 0) {
            Entry *e = g_entries[i];
            v = e->value = value_fix(&e->s, v);  // (its choices may have changed meanwhile)
            value_store(e);
        }
        pthread_mutex_unlock(&g_lock);
        if (i < 0) return CEUS_SETTINGS_ERR_UNKNOWN;
        settings_later(SETTINGS_LATER_MODS);
    }
    if (r->s.on_change) r->s.on_change(r->id, v, r->s.user);
    return CEUS_SETTINGS_OK;
}

int ceus_settings_set(const char *id, double value) {
    Ref r;
    return ref_get(id, &r) ? apply(&r, value) : CEUS_SETTINGS_ERR_UNKNOWN;
}

// The entry for the player's input: any press disarms a CONFIRM action but the one it is on
static int pressed(const char *id, Ref *r) {
    if (!ref_get(id, r)) return CEUS_SETTINGS_ERR_UNKNOWN;
    pthread_mutex_lock(&g_lock);
    if (strcmp(g_armed, r->id)) g_armed[0] = 0;
    pthread_mutex_unlock(&g_lock);
    if ((r->s.enabled && !r->s.enabled(r->s.user)) || (r->s.visible && !r->s.visible(r->s.user))) return CEUS_SETTINGS_ERR_DISABLED;
    return CEUS_SETTINGS_OK;
}

int ceus_settings_step(const char *id, int dir, bool wrap) {
    Ref r;
    int e = pressed(id, &r);
    if (e) return e;
    if (!dir || r.s.type == CEUS_SETTING_ACTION || r.s.type == CEUS_SETTING_KEY) return CEUS_SETTINGS_UNCHANGED;
    double v = ref_value(&r);
    if (r.s.type == CEUS_SETTING_SLIDER) {  // to the next multiple of step from min (a value between two goes to its neighbour)
        double k = (v - r.s.min) / r.s.step;
        k = dir > 0 ? floor(k + 1e-3) + 1 : ceil(k - 1e-3) - 1;
        return apply(&r, r.s.min + k * r.s.step);
    }
    int n = r.s.type == CEUS_SETTING_CHOICE ? r.s.choice_count : 2, i = (int)v + (dir > 0 ? 1 : -1);
    return apply(&r, wrap ? (i + n) % n : i < 0 ? 0 : i >= n ? n - 1 : i);
}

int ceus_settings_activate(const char *id) {
    Ref r;
    int e = pressed(id, &r);
    if (e) return e;
    if (r.s.type == CEUS_SETTING_SLIDER) return CEUS_SETTINGS_UNCHANGED;
    if (r.s.type == CEUS_SETTING_KEY) return ceus_settings_key_capture_begin(id);
    if (r.s.type != CEUS_SETTING_ACTION) return ceus_settings_step(id, 1, true);
    if (r.s.flags & CEUS_SETTING_CONFIRM) {
        pthread_mutex_lock(&g_lock);
        bool armed = !strcmp(g_armed, r.id) && now_s() < g_armed_until;
        snprintf(g_armed, sizeof g_armed, "%s", armed ? "" : r.id);
        g_armed_until = now_s() + CONFIRM_S;
        pthread_mutex_unlock(&g_lock);
        if (!armed) return CEUS_SETTINGS_PRESS_AGAIN;
    }
    r.s.on_change(r.id, 1, r.s.user);
    return CEUS_SETTINGS_OK;
}

int ceus_settings_reset(const char *id) {
    Ref r;
    int e = pressed(id, &r);
    if (e) return e;
    if (r.s.type == CEUS_SETTING_ACTION) return CEUS_SETTINGS_UNCHANGED;
    if (r.s.type == CEUS_SETTING_KEY) return key_reset_entry(&r);
    return apply(&r, r.s.default_value);
}

// ------------------------------------------------------------------ the read side
int ceus_settings_tab_count(void) {
    pthread_mutex_lock(&g_lock);
    int n = g_ntabs;
    pthread_mutex_unlock(&g_lock);
    return n;
}

bool ceus_settings_tab_info(int tab, CeusSettingTabInfo *out) {
    memset(out, 0, sizeof *out);
    pthread_mutex_lock(&g_lock);
    bool ok = tab >= 0 && tab < g_ntabs;
    if (ok) {
        text_copy(out->id, sizeof out->id, g_tabs[tab].id);
        text_copy(out->title, sizeof out->title, g_tabs[tab].title);
        for (int i = 0; i < g_nentries; i++) out->entry_count += !strcmp(g_entries[i]->tab, out->id);
    }
    pthread_mutex_unlock(&g_lock);
    return ok;
}

int ceus_settings_entry_count(const char *tab) {
    int n = 0;
    pthread_mutex_lock(&g_lock);
    for (int i = 0; tab && i < g_nentries; i++) n += !strcmp(g_entries[i]->tab, tab);
    pthread_mutex_unlock(&g_lock);
    return n;
}

bool ceus_settings_info(const char *id, CeusSettingInfo *out) {
    Ref r;
    memset(out, 0, sizeof *out);
    if (!ref_get(id, &r)) return false;
    double v = ref_value(&r);
    char cur_key[64] = "", cur_pad[32] = "";
    if (r.s.type == CEUS_SETTING_KEY) {
        if (r.s.get_key) r.s.get_key(cur_key, (int)sizeof cur_key, cur_pad, (int)sizeof cur_pad, r.s.user);
        else { snprintf(cur_key, sizeof cur_key, "%s", r.key_val); snprintf(cur_pad, sizeof cur_pad, "%s", r.pad_val); }
    }
    out->enabled = !r.s.enabled || r.s.enabled(r.s.user);
    out->visible = !r.s.visible || r.s.visible(r.s.user);
    pthread_mutex_lock(&g_lock);
    key_capture_check_timeout_locked();
    int i = find(r.id);  // (it may be gone, or have other choices, since)
    if (i >= 0) {
        const CeusSetting *s = &g_entries[i]->s;
        v = value_fix(s, v);
        text_copy(out->id, sizeof out->id, r.id);
        text_copy(out->label, sizeof out->label, s->label);
        text_copy(out->description, sizeof out->description, s->description);
        if (s->type == CEUS_SETTING_KEY) key_format_value(r.id, cur_key, cur_pad, out->value_text, sizeof out->value_text);
        else value_text(s, r.id, v, out->value_text, sizeof out->value_text);
        out->type = s->type, out->flags = s->flags, out->choice_count = s->choice_count;
        out->value = v, out->default_value = s->default_value;
        out->min = s->min, out->max = s->max, out->step = s->step;
        if (s->type == CEUS_SETTING_KEY)
            out->restart_pending = (s->flags & CEUS_SETTING_RESTART) &&
                                   (strcmp(cur_key, r.key_start) || strcmp(cur_pad, r.pad_start));
        else out->restart_pending = (s->flags & CEUS_SETTING_RESTART) && s->type != CEUS_SETTING_ACTION && !same(s, v, r.start);
    }
    pthread_mutex_unlock(&g_lock);
    return i >= 0;
}

bool ceus_settings_entry_info(const char *tab, int index, CeusSettingInfo *out) {
    char id[ID_MAX] = "";
    pthread_mutex_lock(&g_lock);
    for (int i = 0, n = 0; tab && i < g_nentries; i++)
        if (!strcmp(g_entries[i]->tab, tab) && n++ == index) { memcpy(id, g_entries[i]->id, sizeof id); break; }
    pthread_mutex_unlock(&g_lock);
    return ceus_settings_info(id, out);
}

bool ceus_settings_choice_text(const char *id, int choice, char *out, int size) {
    if (!out || size < 1) return false;
    out[0] = 0;
    pthread_mutex_lock(&g_lock);
    int i = find(id);
    bool ok = i >= 0 && choice >= 0 && choice < g_entries[i]->s.choice_count;
    if (ok) text_copy(out, (size_t)size, g_entries[i]->s.choices[choice]);
    pthread_mutex_unlock(&g_lock);
    return ok;
}


// ------------------------------------------------------------------ key bindings (CEUS_SETTING_KEY)
static bool ci_eq(const char *a, const char *b) {
    if (!a || !b) return false;
    for (; *a && *b; a++, b++) {
        unsigned char ca = (unsigned char)*a, cb = (unsigned char)*b;
        if (ca >= 'A' && ca <= 'Z') ca += 32;
        if (cb >= 'A' && cb <= 'Z') cb += 32;
        if (ca != cb) return false;
    }
    return *a == *b;
}

static void trim_copy(const char *in, size_t len, char *out, size_t cap) {
    while (len > 0 && (*in == ' ' || *in == '\t')) in++, len--;
    while (len > 0 && (in[len - 1] == ' ' || in[len - 1] == '\t')) len--;
    if (cap == 0) return;
    if (len >= cap) len = cap - 1;
    memcpy(out, in, len);
    out[len] = 0;
}

static bool is_none_name(const char *s) {
    return !s || !*s || ci_eq(s, "None") || ci_eq(s, "Unbound") || ci_eq(s, "(none)");
}

// Standard USB HID / SDL3 scancode table (no SDL3 link dependency required for standalone tests).
typedef struct { int sc; const char *name; } ScName;
static const ScName k_scancodes[] = {
    {4, "A"}, {5, "B"}, {6, "C"}, {7, "D"}, {8, "E"}, {9, "F"}, {10, "G"}, {11, "H"}, {12, "I"}, {13, "J"},
    {14, "K"}, {15, "L"}, {16, "M"}, {17, "N"}, {18, "O"}, {19, "P"}, {20, "Q"}, {21, "R"}, {22, "S"}, {23, "T"},
    {24, "U"}, {25, "V"}, {26, "W"}, {27, "X"}, {28, "Y"}, {29, "Z"},
    {30, "1"}, {31, "2"}, {32, "3"}, {33, "4"}, {34, "5"}, {35, "6"}, {36, "7"}, {37, "8"}, {38, "9"}, {39, "0"},
    {40, "Return"}, {41, "Escape"}, {42, "Backspace"}, {43, "Tab"}, {44, "Space"},
    {45, "-"}, {46, "="}, {47, "["}, {48, "]"}, {49, "\\"}, {50, "#"}, {51, ";"}, {52, "'"}, {53, "`"},
    {54, ","}, {55, "."}, {56, "/"}, {57, "CapsLock"},
    {58, "F1"}, {59, "F2"}, {60, "F3"}, {61, "F4"}, {62, "F5"}, {63, "F6"},
    {64, "F7"}, {65, "F8"}, {66, "F9"}, {67, "F10"}, {68, "F11"}, {69, "F12"},
    {70, "PrintScreen"}, {71, "ScrollLock"}, {72, "Pause"},
    {73, "Insert"}, {74, "Home"}, {75, "PageUp"}, {76, "Delete"}, {77, "End"}, {78, "PageDown"},
    {79, "Right"}, {80, "Left"}, {81, "Down"}, {82, "Up"}, {83, "Numlock"},
    {84, "Keypad /"}, {85, "Keypad *"}, {86, "Keypad -"}, {87, "Keypad +"}, {88, "Keypad Enter"},
    {89, "Keypad 1"}, {90, "Keypad 2"}, {91, "Keypad 3"}, {92, "Keypad 4"}, {93, "Keypad 5"},
    {94, "Keypad 6"}, {95, "Keypad 7"}, {96, "Keypad 8"}, {97, "Keypad 9"}, {98, "Keypad 0"}, {99, "Keypad ."},
    {100, "NonUSBackslash"}, {101, "Application"}, {103, "Keypad ="},
    {104, "F13"}, {105, "F14"}, {106, "F15"}, {107, "F16"}, {108, "F17"}, {109, "F18"},
    {110, "F19"}, {111, "F20"}, {112, "F21"}, {113, "F22"}, {114, "F23"}, {115, "F24"},
    {224, "Left Ctrl"}, {225, "Left Shift"}, {226, "Left Alt"}, {227, "Left GUI"},
    {228, "Right Ctrl"}, {229, "Right Shift"}, {230, "Right Alt"}, {231, "Right GUI"},
};
enum { N_SCANCODES = (int)(sizeof k_scancodes / sizeof *k_scancodes) };

static const char *const k_mouse_canon[5] = {"MouseLeft", "MouseRight", "MouseMiddle", "MouseX1", "MouseX2"};

// Controller button indices 0..27 match SDL_GamepadButton 0..25 + PADB_LTRIGGER(26) + PADB_RTRIGGER(27).
static const char *const k_pad_canon[28] = {
    "B", "A", "Y", "X", "Minus", "Guide", "Plus", "L3", "R3", "L", "R",
    "D-pad Up", "D-pad Down", "D-pad Left", "D-pad Right", "Capture",
    "P1 (R)", "P1 (L)", "P2 (R)", "P2 (L)", "Touchpad",
    "Misc 2", "Misc 3", "Misc 4", "Misc 5", "Misc 6", "ZL", "ZR",
};
static const char *const k_pad_ini_names[28] = {
    "south", "east", "west", "north", "back", "guide", "start", "lstick", "rstick", "lshoulder", "rshoulder",
    "dpad_up", "dpad_down", "dpad_left", "dpad_right", "misc1", "rpaddle1", "lpaddle1", "rpaddle2", "lpaddle2",
    "touchpad", "misc2", "misc3", "misc4", "misc5", "misc6", "ltrigger", "rtrigger",
};

const char *ceus_settings_key_from_scancode(int scancode) {
    for (int i = 0; i < N_SCANCODES; i++) if (k_scancodes[i].sc == scancode) return k_scancodes[i].name;
    return "";
}

int ceus_settings_key_to_scancode(const char *name) {
    if (!name || !*name) return 0;
    if (ci_eq(name, "Enter")) return 40;
    if (ci_eq(name, "Esc")) return 41;
    if (ci_eq(name, "LShift")) return 225;
    if (ci_eq(name, "RShift")) return 229;
    if (ci_eq(name, "LCtrl") || ci_eq(name, "Left Control")) return 224;
    if (ci_eq(name, "RCtrl") || ci_eq(name, "Right Control")) return 228;
    if (ci_eq(name, "LAlt")) return 226;
    if (ci_eq(name, "RAlt")) return 230;
    for (int i = 0; i < N_SCANCODES; i++) if (ci_eq(name, k_scancodes[i].name)) return k_scancodes[i].sc;
    return 0;
}

const char *ceus_settings_key_from_mouse(int mouse_button) {
    return mouse_button >= 0 && mouse_button < 5 ? k_mouse_canon[mouse_button] : "";
}

int ceus_settings_key_to_mouse(const char *name) {
    if (!name || !*name) return -1;
    for (int i = 0; i < 5; i++) if (ci_eq(name, k_mouse_canon[i])) return i;
    if (ci_eq(name, "Mouse1") || ci_eq(name, "LeftClick") || ci_eq(name, "Mouse Left")) return 0;
    if (ci_eq(name, "Mouse2") || ci_eq(name, "RightClick") || ci_eq(name, "Mouse Right")) return 1;
    if (ci_eq(name, "Mouse3") || ci_eq(name, "MiddleClick") || ci_eq(name, "Mouse Middle")) return 2;
    if (ci_eq(name, "Mouse4") || ci_eq(name, "MouseBack") || ci_eq(name, "Mouse Back")) return 3;
    if (ci_eq(name, "Mouse5") || ci_eq(name, "MouseForward") || ci_eq(name, "Mouse Forward")) return 4;
    return -1;
}

const char *ceus_settings_key_from_pad(int pad_button) {
    return pad_button >= 0 && pad_button < 28 ? k_pad_canon[pad_button] : "";
}

int ceus_settings_key_to_pad(const char *name) {
    if (!name || !*name) return -1;
    for (int i = 0; i < 28; i++)
        if (ci_eq(name, k_pad_canon[i]) || ci_eq(name, k_pad_ini_names[i])) return i;
    if (ci_eq(name, "Cross")) return 0;
    if (ci_eq(name, "Circle")) return 1;
    if (ci_eq(name, "Square")) return 2;
    if (ci_eq(name, "Triangle")) return 3;
    if (ci_eq(name, "Select") || ci_eq(name, "View") || ci_eq(name, "Create")) return 4;
    if (ci_eq(name, "Home") || ci_eq(name, "Xbox") || ci_eq(name, "PS")) return 5;
    if (ci_eq(name, "Menu") || ci_eq(name, "Options")) return 6;
    if (ci_eq(name, "LS") || ci_eq(name, "Left stick press")) return 7;
    if (ci_eq(name, "RS") || ci_eq(name, "Right stick press")) return 8;
    if (ci_eq(name, "LB") || ci_eq(name, "L1")) return 9;
    if (ci_eq(name, "RB") || ci_eq(name, "R1")) return 10;
    if (ci_eq(name, "DPadUp")) return 11;
    if (ci_eq(name, "DPadDown")) return 12;
    if (ci_eq(name, "DPadLeft")) return 13;
    if (ci_eq(name, "DPadRight")) return 14;
    if (ci_eq(name, "Share") || ci_eq(name, "Mute")) return 15;
    if (ci_eq(name, "LT") || ci_eq(name, "L2")) return 26;
    if (ci_eq(name, "RT") || ci_eq(name, "R2")) return 27;
    return -1;
}

bool ceus_settings_key_is_reserved(const char *name) {
    if (!name || !*name) return false;
    return ci_eq(name, "Return") || ci_eq(name, "Enter") || ci_eq(name, "Keypad Enter") ||
           ci_eq(name, "Escape") || ci_eq(name, "Esc") ||
           ci_eq(name, "F1") || ci_eq(name, "F11") || ci_eq(name, "F12") ||
           ci_eq(name, "Guide");
}

static bool key_canon_kb(const char *in, char *out, size_t cap) {
    if (is_none_name(in)) { if (cap) out[0] = 0; return true; }
    int mb = ceus_settings_key_to_mouse(in);
    if (mb >= 0) { snprintf(out, cap, "%s", k_mouse_canon[mb]); return true; }
    int sc = ceus_settings_key_to_scancode(in);
    if (sc > 0) { snprintf(out, cap, "%s", ceus_settings_key_from_scancode(sc)); return true; }
    return false;
}

static bool key_canon_pad(const char *in, char *out, size_t cap) {
    if (is_none_name(in)) { if (cap) out[0] = 0; return true; }
    int pb = ceus_settings_key_to_pad(in);
    if (pb >= 0) { snprintf(out, cap, "%s", k_pad_canon[pb]); return true; }
    return false;
}

// Check whether a key string (single name or "Key + MouseX1" composite from external get_key) contains `canon`.
static bool kb_has_token(const char *list, const char *canon) {
    if (!list || !*list || !canon || !*canon) return false;
    const char *p = list;
    while (*p) {
        const char *sep = strstr(p, " + ");
        size_t len = sep ? (size_t)(sep - p) : strlen(p);
        char tok[64], ctok[64];
        trim_copy(p, len, tok, sizeof tok);
        if (key_canon_kb(tok, ctok, sizeof ctok) && ctok[0] && !strcmp(ctok, canon)) return true;
        if (!sep) break;
        p = sep + 3;
    }
    return false;
}

static bool kb_list_held_locked(const char *list) {
    if (!list || !*list) return false;
    const char *p = list;
    while (*p) {
        const char *sep = strstr(p, " + ");
        size_t len = sep ? (size_t)(sep - p) : strlen(p);
        char tok[64];
        trim_copy(p, len, tok, sizeof tok);
        int mb = ceus_settings_key_to_mouse(tok);
        if (mb >= 0 && g_down_mouse[mb]) return true;
        int sc = ceus_settings_key_to_scancode(tok);
        if (sc > 0 && sc < 512 && g_down_sc[sc]) return true;
        if (!sep) break;
        p = sep + 3;
    }
    return false;
}

static bool pad_held_locked(const char *pad_name) {
    if (!pad_name || !*pad_name) return false;
    int pb = ceus_settings_key_to_pad(pad_name);
    return pb >= 0 && pb < 28 && g_down_pad[pb];
}

static double capture_timeout_s(void) {
    const char *e = getenv("CEUS_KEY_CAPTURE_MS");
    if (e && *e) {
        long ms = strtol(e, NULL, 10);
        if (ms >= 50 && ms <= 60000) return (double)ms * 1e-3;
    }
    return (double)CEUS_KEY_CAPTURE_MS * 1e-3;
}

static void key_set_result_locked(int kind, const char *id, const char *conflict) {
    g_cap_res_kind = kind;
    snprintf(g_cap_res_id, sizeof g_cap_res_id, "%s", id ? id : "");
    snprintf(g_cap_res_conflict, sizeof g_cap_res_conflict, "%s", conflict ? conflict : "");
    g_cap_res_serial++;
}

static void key_capture_check_timeout_locked(void) {
    if (g_cap_id[0] && now_s() >= g_cap_deadline) {
        char id[ID_MAX];
        memcpy(id, g_cap_id, sizeof id);
        g_cap_id[0] = 0;
        key_set_result_locked(CEUS_KEY_CAP_TIMEOUT, id, NULL);
    }
}

static void key_format_value(const char *id, const char *key, const char *pad, char *out, size_t cap) {
    if (g_cap_id[0] && !strcmp(g_cap_id, id)) {
        text_copy(out, cap, UI_TR("Press a key...", "Pressione uma tecla..."));
        return;
    }
    char b[128];
    bool hk = key && *key, hp = pad && *pad;
    if (hk && hp) snprintf(b, sizeof b, "%s / %s", key, pad);
    else if (hk) snprintf(b, sizeof b, "%s", key);
    else if (hp) snprintf(b, sizeof b, "%s", pad);
    else snprintf(b, sizeof b, "%s", UI_TR("None", "Nenhum"));
    text_copy(out, cap, b);
}

static void key_store(const Entry *e) {
    char b[128];
    if (!e->key_val[0] && !e->pad_val[0]) snprintf(b, sizeof b, "None");
    else if (e->key_val[0] && !e->pad_val[0] && !e->pad_def[0]) snprintf(b, sizeof b, "%s", e->key_val);
    else snprintf(b, sizeof b, "%s | %s", e->key_val[0] ? e->key_val : "None", e->pad_val[0] ? e->pad_val : "None");
    store_put(e->id, b);
}

static void key_load(Entry *e) {
    snprintf(e->key_val, sizeof e->key_val, "%s", e->key_def);
    snprintf(e->pad_val, sizeof e->pad_val, "%s", e->pad_def);
    const char *t;
    store_load();
    if (store_line(e->id, &t) < 0) return;
    char raw[128];
    trim_copy(t, strlen(t), raw, sizeof raw);
    if (!raw[0]) return;
    const char *sep = strstr(raw, " | ");
    if (!sep && strcmp(raw, "/") && strcmp(raw, "Keypad /")) sep = strstr(raw, " / ");
    if (sep) {
        char lk[64], rp[32], ck[64], cp[32];
        trim_copy(raw, (size_t)(sep - raw), lk, sizeof lk);
        trim_copy(sep + 3, strlen(sep + 3), rp, sizeof rp);
        if (key_canon_kb(lk, ck, sizeof ck) && (!ck[0] || !ceus_settings_key_is_reserved(ck)))
            snprintf(e->key_val, sizeof e->key_val, "%s", ck);
        if (!(e->s.flags & CEUS_KEY_NO_PAD) && key_canon_pad(rp, cp, sizeof cp) &&
            (!cp[0] || !ceus_settings_key_is_reserved(cp)))
            snprintf(e->pad_val, sizeof e->pad_val, "%s", cp);
        return;
    }
    if (is_none_name(raw)) { e->key_val[0] = 0; e->pad_val[0] = 0; return; }
    char ck[64], cp[32];
    if (key_canon_kb(raw, ck, sizeof ck) && !ceus_settings_key_is_reserved(ck)) {
        snprintf(e->key_val, sizeof e->key_val, "%s", ck);
    } else if (!(e->s.flags & CEUS_KEY_NO_PAD) && key_canon_pad(raw, cp, sizeof cp) && !ceus_settings_key_is_reserved(cp)) {
        e->key_val[0] = 0;
        snprintf(e->pad_val, sizeof e->pad_val, "%s", cp);
    }
}

static void key_recompute_consumed_locked(void) {
    memset(g_consumed_sc, 0, sizeof g_consumed_sc);
    memset(g_consumed_mouse, 0, sizeof g_consumed_mouse);
    memset(g_consumed_pad, 0, sizeof g_consumed_pad);
    if (g_key_suppressed || g_cap_id[0]) return;
    for (int i = 0; i < g_nentries; i++) {
        const Entry *e = g_entries[i];
        if (e->s.type != CEUS_SETTING_KEY || !(e->s.flags & CEUS_KEY_CONSUME) || !e->held) continue;
        if (e->key_val[0]) {
            int mb = ceus_settings_key_to_mouse(e->key_val);
            if (mb >= 0 && g_down_mouse[mb]) g_consumed_mouse[mb] = true;
            int sc = ceus_settings_key_to_scancode(e->key_val);
            if (sc > 0 && sc < 512 && g_down_sc[sc]) g_consumed_sc[sc] = true;
        }
        if (e->pad_val[0]) {
            int pb = ceus_settings_key_to_pad(e->pad_val);
            if (pb >= 0 && pb < 28 && g_down_pad[pb]) g_consumed_pad[pb] = true;
        }
    }
}

typedef struct {
    char id[ID_MAX];
    void (*on_key)(const char *, bool, void *);
    void *user;
    bool pressed;
} KeyEdge;

// Recompute held state for all stored CEUS_SETTING_KEY entries and invoke on_key callbacks outside g_lock.
static void key_sync_held_edges(void) {
    KeyEdge edges[64];
    int nedges = 0;
    pthread_mutex_lock(&g_lock);
    key_capture_check_timeout_locked();
    bool sup = g_key_suppressed || g_cap_id[0] != 0;
    for (int i = 0; i < g_nentries; i++) {
        Entry *e = g_entries[i];
        if (e->s.type != CEUS_SETTING_KEY || e->s.get_key) continue;
        bool now_held = !sup && (kb_list_held_locked(e->key_val) || pad_held_locked(e->pad_val));
        if (now_held != e->held) {
            e->held = now_held;
            if (e->s.on_key && nedges < (int)(sizeof edges / sizeof *edges)) {
                memcpy(edges[nedges].id, e->id, sizeof edges[nedges].id);
                edges[nedges].on_key = e->s.on_key;
                edges[nedges].user = e->s.user;
                edges[nedges].pressed = now_held;
                nedges++;
            }
        }
    }
    key_recompute_consumed_locked();
    pthread_mutex_unlock(&g_lock);
    for (int i = 0; i < nedges; i++) edges[i].on_key(edges[i].id, edges[i].pressed, edges[i].user);
}

bool ceus_settings_key_get(const char *id, char *key_out, int key_cap, char *pad_out, int pad_cap) {
    if (key_out && key_cap > 0) key_out[0] = 0;
    if (pad_out && pad_cap > 0) pad_out[0] = 0;
    Ref r;
    if (!ref_get(id, &r) || r.s.type != CEUS_SETTING_KEY) return false;
    char k[64] = "", p[32] = "";
    if (r.s.get_key) r.s.get_key(k, (int)sizeof k, p, (int)sizeof p, r.s.user);
    else { snprintf(k, sizeof k, "%s", r.key_val); snprintf(p, sizeof p, "%s", r.pad_val); }
    if (key_out && key_cap > 0) text_copy(key_out, (size_t)key_cap, k);
    if (pad_out && pad_cap > 0) text_copy(pad_out, (size_t)pad_cap, p);
    return true;
}

typedef struct {
    char id[ID_MAX], label[128], key_val[64], pad_val[32], key_def[64], pad_def[32];
    unsigned flags;
    void (*get_key)(char *, int, char *, int, void *);
    void (*set_key)(const char *, const char *, void *);
    void (*on_change)(const char *, double, void *);
    void *user;
} KeySnap;

static int key_snapshot_all(KeySnap **out_list) {
    pthread_mutex_lock(&g_lock);
    int cap = g_nentries, n = 0;
    KeySnap *list = cap ? calloc((size_t)cap, sizeof *list) : NULL;
    for (int i = 0; list && i < g_nentries; i++) {
        const Entry *e = g_entries[i];
        if (e->s.type != CEUS_SETTING_KEY) continue;
        memcpy(list[n].id, e->id, sizeof list[n].id);
        text_copy(list[n].label, sizeof list[n].label, e->s.label);
        memcpy(list[n].key_val, e->key_val, sizeof list[n].key_val);
        memcpy(list[n].pad_val, e->pad_val, sizeof list[n].pad_val);
        memcpy(list[n].key_def, e->key_def, sizeof list[n].key_def);
        memcpy(list[n].pad_def, e->pad_def, sizeof list[n].pad_def);
        list[n].flags = e->s.flags;
        list[n].get_key = e->s.get_key;
        list[n].set_key = e->s.set_key;
        list[n].on_change = e->s.on_change;
        list[n].user = e->s.user;
        n++;
    }
    pthread_mutex_unlock(&g_lock);
    for (int i = 0; i < n; i++) {
        if (list[i].get_key)
            list[i].get_key(list[i].key_val, (int)sizeof list[i].key_val,
                            list[i].pad_val, (int)sizeof list[i].pad_val, list[i].user);
    }
    *out_list = list;
    return n;
}

static bool key_find_conflict_in(const KeySnap *list, int n, const char *exclude_id, const char *canon,
                                 bool is_pad, bool prefer_core, int *idx_out, CeusSettingKeyConflict *out) {
    if (!canon || !*canon) return false;
    int hit = -1;
    for (int pass = prefer_core ? 0 : 1; pass < 2 && hit < 0; pass++) {
        for (int i = 0; i < n; i++) {
            if (exclude_id && !strcmp(list[i].id, exclude_id)) continue;
            if (pass == 0 && !(list[i].flags & CEUS_KEY_CORE)) continue;
            bool match = is_pad ? (list[i].pad_val[0] && ci_eq(list[i].pad_val, canon))
                                : kb_has_token(list[i].key_val, canon);
            if (match) { hit = i; break; }
        }
    }
    if (hit < 0) return false;
    if (idx_out) *idx_out = hit;
    if (out) {
        memset(out, 0, sizeof *out);
        memcpy(out->id, list[hit].id, sizeof out->id);
        memcpy(out->label, list[hit].label, sizeof out->label);
        out->is_core = (list[hit].flags & CEUS_KEY_CORE) != 0;
        out->is_pad = is_pad;
    }
    return true;
}

bool ceus_settings_key_conflict(const char *exclude_id, const char *input_name, bool is_pad,
                                CeusSettingKeyConflict *out) {
    if (out) memset(out, 0, sizeof *out);
    char canon[64] = "";
    bool ok = is_pad ? key_canon_pad(input_name, canon, sizeof canon) : key_canon_kb(input_name, canon, sizeof canon);
    if (!ok || !canon[0]) return false;
    KeySnap *list = NULL;
    int n = key_snapshot_all(&list);
    bool found = key_find_conflict_in(list, n, exclude_id, canon, is_pad, false, NULL, out);
    free(list);
    return found;
}

// Extract only the keyboard token (ignoring any " + Mouse*" suffix) from a composite key string.
static void kb_primary_token(const char *list, char *out, size_t cap) {
    if (cap) out[0] = 0;
    if (!list || !*list) return;
    const char *p = list;
    while (*p) {
        const char *sep = strstr(p, " + ");
        size_t len = sep ? (size_t)(sep - p) : strlen(p);
        char tok[64];
        trim_copy(p, len, tok, sizeof tok);
        if (ceus_settings_key_to_mouse(tok) < 0 && ceus_settings_key_to_scancode(tok) > 0) {
            snprintf(out, cap, "%s", tok);
            return;
        }
        if (!sep) break;
        p = sep + 3;
    }
}

static int key_apply(const char *id, const char *new_key_in, const char *new_pad_in,
                     bool allow_reserved, bool record_result) {
    Ref r;
    if (!ref_get(id, &r)) return CEUS_SETTINGS_ERR_UNKNOWN;
    if (r.s.type != CEUS_SETTING_KEY) return CEUS_SETTINGS_ERR_ARGUMENT;

    char ckey[64] = "", cpad[32] = "";
    bool set_k = new_key_in != NULL, set_p = new_pad_in != NULL;
    if (!set_k && !set_p) return CEUS_SETTINGS_UNCHANGED;
    if (set_k) {
        if (!key_canon_kb(new_key_in, ckey, sizeof ckey)) return CEUS_SETTINGS_ERR_ARGUMENT;
        if (!allow_reserved && ckey[0] && ceus_settings_key_is_reserved(ckey)) {
            if (record_result) {
                pthread_mutex_lock(&g_lock);
                key_set_result_locked(CEUS_KEY_CAP_RESERVED, r.id, ckey);
                pthread_mutex_unlock(&g_lock);
            }
            return CEUS_SETTINGS_ERR_RESERVED;
        }
    }
    if (set_p) {
        if ((r.s.flags & CEUS_KEY_NO_PAD) && !is_none_name(new_pad_in)) return CEUS_SETTINGS_ERR_ARGUMENT;
        if (!key_canon_pad(new_pad_in, cpad, sizeof cpad)) return CEUS_SETTINGS_ERR_ARGUMENT;
        if (!allow_reserved && cpad[0] && ceus_settings_key_is_reserved(cpad)) {
            if (record_result) {
                pthread_mutex_lock(&g_lock);
                key_set_result_locked(CEUS_KEY_CAP_RESERVED, r.id, cpad);
                pthread_mutex_unlock(&g_lock);
            }
            return CEUS_SETTINGS_ERR_RESERVED;
        }
    }

    KeySnap *list = NULL;
    int n = key_snapshot_all(&list);
    int self = -1;
    for (int i = 0; i < n; i++) if (!strcmp(list[i].id, r.id)) { self = i; break; }
    if (self < 0) { free(list); return CEUS_SETTINGS_ERR_UNKNOWN; }

    bool same_k = !set_k || (ckey[0] ? (list[self].get_key ? kb_has_token(list[self].key_val, ckey) : !strcmp(list[self].key_val, ckey))
                                     : !list[self].key_val[0]);
    bool same_p = !set_p || !strcmp(list[self].pad_val, cpad);
    if (same_k && same_p) {
        if (record_result) {
            pthread_mutex_lock(&g_lock);
            key_set_result_locked(CEUS_KEY_CAP_SET, r.id, NULL);
            pthread_mutex_unlock(&g_lock);
        }
        free(list);
        return CEUS_SETTINGS_UNCHANGED;
    }

    bool self_core = (list[self].flags & CEUS_KEY_CORE) != 0;
    int swap_k_idx = -1, swap_p_idx = -1;
    CeusSettingKeyConflict conf = {0};
    bool has_conf = false, did_swap = false;

    if (set_k && ckey[0]) {
        int hit = -1;
        if (key_find_conflict_in(list, n, r.id, ckey, false, self_core, &hit, &conf)) {
            has_conf = true;
            if (self_core && conf.is_core) { swap_k_idx = hit; did_swap = true; }
        }
    }
    if (set_p && cpad[0]) {
        int hit = -1;
        CeusSettingKeyConflict pconf = {0};
        if (key_find_conflict_in(list, n, r.id, cpad, true, self_core, &hit, &pconf)) {
            if (!has_conf || (self_core && pconf.is_core)) conf = pconf;
            has_conf = true;
            if (self_core && pconf.is_core) { swap_p_idx = hit; did_swap = true; }
        }
    }

    // Apply swap to displaced core entry first (before overwriting self, using self's previous binding)
    if (swap_k_idx >= 0) {
        bool is_mouse = ceus_settings_key_to_mouse(ckey) >= 0;
        if (!is_mouse) {  // keyboard swap: displaced core slot takes self's previous keyboard key
            char old_kb[64];
            kb_primary_token(list[self].key_val, old_kb, sizeof old_kb);
            if (list[swap_k_idx].set_key) list[swap_k_idx].set_key(old_kb, NULL, list[swap_k_idx].user);
            else {
                pthread_mutex_lock(&g_lock);
                int idx = find(list[swap_k_idx].id);
                if (idx >= 0) { snprintf(g_entries[idx]->key_val, sizeof g_entries[idx]->key_val, "%s", old_kb); key_store(g_entries[idx]); }
                pthread_mutex_unlock(&g_lock);
                settings_later(SETTINGS_LATER_MODS);
            }
        }
    }
    if (swap_p_idx >= 0) {
        const char *old_pad = list[self].pad_val;
        if (list[swap_p_idx].set_key) list[swap_p_idx].set_key(NULL, old_pad, list[swap_p_idx].user);
        else {
            pthread_mutex_lock(&g_lock);
            int idx = find(list[swap_p_idx].id);
            if (idx >= 0) { snprintf(g_entries[idx]->pad_val, sizeof g_entries[idx]->pad_val, "%s", old_pad); key_store(g_entries[idx]); }
            pthread_mutex_unlock(&g_lock);
            settings_later(SETTINGS_LATER_MODS);
        }
    }

    // Apply new binding to self
    if (list[self].set_key) {
        list[self].set_key(set_k ? ckey : NULL, set_p ? cpad : NULL, list[self].user);
    } else {
        pthread_mutex_lock(&g_lock);
        int idx = find(r.id);
        if (idx >= 0) {
            if (set_k) snprintf(g_entries[idx]->key_val, sizeof g_entries[idx]->key_val, "%s", ckey);
            if (set_p) snprintf(g_entries[idx]->pad_val, sizeof g_entries[idx]->pad_val, "%s", cpad);
            key_store(g_entries[idx]);
        }
        pthread_mutex_unlock(&g_lock);
        if (idx < 0) { free(list); return CEUS_SETTINGS_ERR_UNKNOWN; }
        settings_later(SETTINGS_LATER_MODS);
    }

    if (record_result) {
        pthread_mutex_lock(&g_lock);
        key_set_result_locked(did_swap ? CEUS_KEY_CAP_SWAPPED : has_conf ? CEUS_KEY_CAP_SHARED : CEUS_KEY_CAP_SET,
                              r.id, has_conf ? conf.label : NULL);
        pthread_mutex_unlock(&g_lock);
    }
    key_sync_held_edges();
    if (list[self].on_change) list[self].on_change(r.id, 1, list[self].user);
    free(list);
    return has_conf ? CEUS_SETTINGS_CONFLICT : CEUS_SETTINGS_OK;
}

int ceus_settings_key_set(const char *id, const char *key, const char *pad) {
    return key_apply(id, key, pad, false, true);
}

static int key_reset_entry(const Ref *r) {
    // Restore Defaults restores the entry's default key and pad cleanly (including legacy core defaults like Return).
    // For CEUS_KEY_CORE: swap away any other core entry holding our default only if its own default differs.
    if (r->s.flags & CEUS_KEY_CORE) {
        KeySnap *list = NULL;
        int n = key_snapshot_all(&list);
        int self = -1;
        for (int i = 0; i < n; i++) if (!strcmp(list[i].id, r->id)) { self = i; break; }
        if (self >= 0) {
            if (r->key_def[0]) {
                int hit = -1;
                CeusSettingKeyConflict c;
                if (key_find_conflict_in(list, n, r->id, r->key_def, false, true, &hit, &c) && c.is_core &&
                    strcmp(list[hit].key_def, r->key_def)) {
                    char old_kb[64];
                    kb_primary_token(list[self].key_val, old_kb, sizeof old_kb);
                    if (list[hit].set_key) list[hit].set_key(old_kb, NULL, list[hit].user);
                }
            }
            if (r->pad_def[0]) {
                int hit = -1;
                CeusSettingKeyConflict c;
                if (key_find_conflict_in(list, n, r->id, r->pad_def, true, true, &hit, &c) && c.is_core &&
                    strcmp(list[hit].pad_def, r->pad_def)) {
                    if (list[hit].set_key) list[hit].set_key(NULL, list[self].pad_val, list[hit].user);
                }
            }
            bool changed = strcmp(list[self].key_val, r->key_def) || strcmp(list[self].pad_val, r->pad_def);
            if (list[self].set_key) list[self].set_key(r->key_def, (r->s.flags & CEUS_KEY_NO_PAD) ? NULL : r->pad_def, list[self].user);
            free(list);
            key_sync_held_edges();
            if (changed && r->s.on_change) r->s.on_change(r->id, 1, r->s.user);
            return changed ? CEUS_SETTINGS_OK : CEUS_SETTINGS_UNCHANGED;
        }
        free(list);
        return CEUS_SETTINGS_ERR_UNKNOWN;
    }
    int e = key_apply(r->id, r->key_def, (r->s.flags & CEUS_KEY_NO_PAD) ? NULL : r->pad_def, true, false);
    return e == CEUS_SETTINGS_CONFLICT ? CEUS_SETTINGS_OK : e;
}

int ceus_settings_key_capture_begin(const char *id) {
    Ref r;
    int e = pressed(id, &r);
    if (e) return e;
    if (r.s.type != CEUS_SETTING_KEY) return CEUS_SETTINGS_ERR_ARGUMENT;
    pthread_mutex_lock(&g_lock);
    snprintf(g_cap_id, sizeof g_cap_id, "%s", r.id);
    g_cap_deadline = now_s() + capture_timeout_s();
    pthread_mutex_unlock(&g_lock);
    key_sync_held_edges();  // suppress active mod keys while capturing
    return CEUS_SETTINGS_OK;
}

void ceus_settings_key_capture_cancel(void) {
    bool was = false;
    pthread_mutex_lock(&g_lock);
    if (g_cap_id[0]) {
        char id[ID_MAX];
        memcpy(id, g_cap_id, sizeof id);
        g_cap_id[0] = 0;
        key_set_result_locked(CEUS_KEY_CAP_CANCELLED, id, NULL);
        was = true;
    }
    pthread_mutex_unlock(&g_lock);
    if (was) key_sync_held_edges();
}

bool ceus_settings_key_capture_active(char *id_out, int id_cap, int *ms_left) {
    pthread_mutex_lock(&g_lock);
    key_capture_check_timeout_locked();
    bool active = g_cap_id[0] != 0;
    if (id_out && id_cap > 0) text_copy(id_out, (size_t)id_cap, active ? g_cap_id : "");
    if (ms_left) {
        double left = active ? (g_cap_deadline - now_s()) * 1000.0 : 0.0;
        *ms_left = left > 0 ? (int)ceil(left) : 0;
    }
    pthread_mutex_unlock(&g_lock);
    return active;
}

int ceus_settings_key_last_result(char *id_out, int id_cap, char *conflict_label, int conflict_cap, int *serial) {
    pthread_mutex_lock(&g_lock);
    key_capture_check_timeout_locked();
    int kind = g_cap_res_kind;
    if (id_out && id_cap > 0) text_copy(id_out, (size_t)id_cap, g_cap_res_id);
    if (conflict_label && conflict_cap > 0) text_copy(conflict_label, (size_t)conflict_cap, g_cap_res_conflict);
    if (serial) *serial = g_cap_res_serial;
    pthread_mutex_unlock(&g_lock);
    return kind;
}

void ceus_settings_key_set_suppressed(bool suppressed) {
    bool changed = false;
    pthread_mutex_lock(&g_lock);
    if (g_key_suppressed != suppressed) {
        g_key_suppressed = suppressed;
        changed = true;
    }
    pthread_mutex_unlock(&g_lock);
    if (changed) key_sync_held_edges();
}

bool ceus_settings_key_suppressed(void) {
    pthread_mutex_lock(&g_lock);
    key_capture_check_timeout_locked();
    bool sup = g_key_suppressed || g_cap_id[0] != 0;
    pthread_mutex_unlock(&g_lock);
    return sup;
}

bool ceus_settings_key_held(const char *id) {
    if (!id || !*id) return false;
    pthread_mutex_lock(&g_lock);
    key_capture_check_timeout_locked();
    bool sup = g_key_suppressed || g_cap_id[0] != 0;
    int i = find(id);
    bool held = !sup && i >= 0 && g_entries[i]->s.type == CEUS_SETTING_KEY && !g_entries[i]->s.get_key && g_entries[i]->held;
    Ref ext = {0};
    bool is_ext = !sup && i >= 0 && g_entries[i]->s.type == CEUS_SETTING_KEY && g_entries[i]->s.get_key != NULL;
    if (is_ext) ref_of(g_entries[i], &ext);
    pthread_mutex_unlock(&g_lock);
    if (is_ext) {
        char k[64] = "", p[32] = "";
        ext.s.get_key(k, (int)sizeof k, p, (int)sizeof p, ext.s.user);
        pthread_mutex_lock(&g_lock);
        held = !g_key_suppressed && !g_cap_id[0] && (kb_list_held_locked(k) || pad_held_locked(p));
        pthread_mutex_unlock(&g_lock);
    }
    return held;
}

bool ceus_settings_key_is_consumed(const char *input_name, bool is_pad) {
    if (!input_name || !*input_name) return false;
    pthread_mutex_lock(&g_lock);
    key_capture_check_timeout_locked();
    bool res = false;
    if (g_cap_id[0]) res = true;
    else if (is_pad) {
        int pb = ceus_settings_key_to_pad(input_name);
        if (pb >= 0 && pb < 28) res = g_consumed_pad[pb] || g_suppress_pad[pb];
    } else {
        int mb = ceus_settings_key_to_mouse(input_name);
        if (mb >= 0) res = g_consumed_mouse[mb] || g_suppress_mouse[mb];
        else {
            int sc = ceus_settings_key_to_scancode(input_name);
            if (sc > 0 && sc < 512) res = g_consumed_sc[sc] || g_suppress_sc[sc];
        }
    }
    pthread_mutex_unlock(&g_lock);
    return res;
}

bool ceus_settings_key_input(const char *input_name, bool is_pad, bool down) {
    if (!input_name || !*input_name) return false;
    int sc = 0, mb = -1, pb = -1;
    char canon[64] = "";
    if (is_pad) {
        pb = ceus_settings_key_to_pad(input_name);
        if (pb < 0 || pb >= 28) return false;
        snprintf(canon, sizeof canon, "%s", k_pad_canon[pb]);
    } else {
        mb = ceus_settings_key_to_mouse(input_name);
        if (mb >= 0) snprintf(canon, sizeof canon, "%s", k_mouse_canon[mb]);
        else {
            sc = ceus_settings_key_to_scancode(input_name);
            if (sc <= 0 || sc >= 512) return false;
            snprintf(canon, sizeof canon, "%s", ceus_settings_key_from_scancode(sc));
        }
    }

    char cap_id[ID_MAX] = "";
    unsigned cap_flags = 0;
    pthread_mutex_lock(&g_lock);
    key_capture_check_timeout_locked();
    if (g_cap_id[0]) {
        memcpy(cap_id, g_cap_id, sizeof cap_id);
        int ci = find(cap_id);
        if (ci >= 0) cap_flags = g_entries[ci]->s.flags;
    }
    // Check release suppression from a just-completed capture so neither press nor release reaches the game/menu.
    if (!cap_id[0] && !down) {
        bool sup_up = false;
        if (is_pad && g_suppress_pad[pb]) { g_suppress_pad[pb] = false; g_down_pad[pb] = false; sup_up = true; }
        else if (!is_pad && mb >= 0 && g_suppress_mouse[mb]) { g_suppress_mouse[mb] = false; g_down_mouse[mb] = false; sup_up = true; }
        else if (!is_pad && sc > 0 && g_suppress_sc[sc]) { g_suppress_sc[sc] = false; g_down_sc[sc] = false; sup_up = true; }
        if (sup_up) {
            pthread_mutex_unlock(&g_lock);
            return true;
        }
    }
    if (!cap_id[0]) {
        if (is_pad) g_down_pad[pb] = down;
        else if (mb >= 0) g_down_mouse[mb] = down;
        else g_down_sc[sc] = down;
    }
    pthread_mutex_unlock(&g_lock);

    // Active capture: intercept BEFORE the game or menu sees it!
    if (cap_id[0]) {
        if (!down) return true;  // ignore release of the confirm key that opened capture
        if (!is_pad && ci_eq(canon, "Escape")) {
            pthread_mutex_lock(&g_lock);
            g_cap_id[0] = 0;
            g_suppress_sc[sc] = true;
            key_set_result_locked(CEUS_KEY_CAP_CANCELLED, cap_id, NULL);
            pthread_mutex_unlock(&g_lock);
            key_sync_held_edges();
            return true;
        }
        if (ceus_settings_key_is_reserved(canon)) {
            pthread_mutex_lock(&g_lock);
            if (is_pad) g_suppress_pad[pb] = true;
            else if (sc > 0) g_suppress_sc[sc] = true;
            key_set_result_locked(CEUS_KEY_CAP_RESERVED, cap_id, canon);
            pthread_mutex_unlock(&g_lock);
            return true;
        }
        if (is_pad && (cap_flags & CEUS_KEY_NO_PAD)) return true;  // keyboard-only row ignores pad buttons
        pthread_mutex_lock(&g_lock);
        g_cap_id[0] = 0;
        if (is_pad) g_suppress_pad[pb] = true;
        else if (mb >= 0) g_suppress_mouse[mb] = true;
        else if (sc > 0) g_suppress_sc[sc] = true;
        pthread_mutex_unlock(&g_lock);
        key_apply(cap_id, is_pad ? NULL : canon, is_pad ? canon : NULL, false, true);
        return true;
    }

    // Normal gameplay: update held state, fire edge callbacks, and report CEUS_KEY_CONSUME hiding.
    key_sync_held_edges();
    bool consumed = false;
    pthread_mutex_lock(&g_lock);
    if (is_pad) consumed = g_consumed_pad[pb];
    else if (mb >= 0) consumed = g_consumed_mouse[mb];
    else consumed = g_consumed_sc[sc];
    pthread_mutex_unlock(&g_lock);
    return consumed;
}
