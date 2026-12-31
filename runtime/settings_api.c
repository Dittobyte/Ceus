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
} Entry;
typedef struct { CeusSetting s; char id[ID_MAX]; double value, start; } Ref;  // an entry as copied out of the lock: no strings but id

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER, g_save_lock = PTHREAD_MUTEX_INITIALIZER;
static Tab *g_tabs;
static Entry **g_entries;
static int g_ntabs, g_nentries;
static _Atomic uint32_t g_generation = 1;
static char g_armed[ID_MAX];  // the CONFIRM action pressed once, until g_armed_until
static double g_armed_until;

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
    memcpy(r->id, e->id, sizeof r->id);
    r->value = e->value, r->start = e->start;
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
    if (s.type < CEUS_SETTING_TOGGLE || s.type > CEUS_SETTING_ACTION) why = "unknown type";
    else if (s.type != CEUS_SETTING_ACTION && !s.get != !s.set) why = "get and set go together";
    else if (s.type == CEUS_SETTING_ACTION && !s.on_change) why = "an action needs on_change";
    else if (s.type == CEUS_SETTING_CHOICE) why = choices_bad(s.choices, s.choice_keys, s.choice_count, !s.get);
    else if (s.type == CEUS_SETTING_SLIDER) {
        if (!isfinite(s.min) || !isfinite(s.max) || !(s.min < s.max) || !isfinite(s.step) || s.step < 0) why = "a slider needs min < max and step >= 0";
        else if (s.format && !format_kind(s.format)) why = "format needs exactly one of %d %f %g %e";
    }
    if (why) return fail(CEUS_SETTINGS_ERR_ARGUMENT, s.id, why);
    if (s.type == CEUS_SETTING_ACTION) s.get = NULL, s.set = NULL;
    if (s.type != CEUS_SETTING_CHOICE) s.choices = s.choice_keys = NULL, s.choice_count = 0;
    if (s.type == CEUS_SETTING_SLIDER && s.step == 0) {  // about 20 steps, each 1, 2 or 5 times a power of ten
        double raw = (s.max - s.min) / 20, p = pow(10, floor(log10(raw))), m = raw / p;
        s.step = (m < 1.5 ? 1 : m < 3.5 ? 2 : m < 7.5 ? 5 : 10) * p;
    }
    double def = value_fix(&s, s.default_value);
    if (s.type != CEUS_SETTING_ACTION && !same(&s, def, s.default_value)) LOG("[settings] \"%s\": its default is out of range\n", s.id);
    s.default_value = def;

    Entry *e = calloc(1, sizeof *e);
    if (!e) return CEUS_SETTINGS_ERR_MEMORY;
    e->s = s;
    snprintf(e->id, sizeof e->id, "%s", s.id);
    snprintf(e->tab, sizeof e->tab, "%s", tab);
    e->s.id = e->s.tab = NULL;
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

    pthread_mutex_lock(&g_lock);
    if (!r && find(e->id) >= 0) r = CEUS_SETTINGS_ERR_EXISTS;
    if (!r) {
        Entry **l = realloc(g_entries, (size_t)(g_nentries + 1) * sizeof *l);
        if (l) g_entries = l;
        if (!l || (find_tab(tab) < 0 && tab_new(tab, NULL, true) < 0)) r = CEUS_SETTINGS_ERR_MEMORY;
    }
    if (!r) {
        if (!s.get && s.type != CEUS_SETTING_ACTION) e->value = e->start = value_loaded(e);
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
    return ref_get(id, &r) ? ref_value(&r) : 0;
}

static int apply(const Ref *r, double v) {
    if (r->s.type == CEUS_SETTING_ACTION || isnan(v)) return CEUS_SETTINGS_ERR_ARGUMENT;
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
    if (!dir || r.s.type == CEUS_SETTING_ACTION) return CEUS_SETTINGS_UNCHANGED;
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
    return e ? e : r.s.type == CEUS_SETTING_ACTION ? CEUS_SETTINGS_UNCHANGED : apply(&r, r.s.default_value);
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
    out->enabled = !r.s.enabled || r.s.enabled(r.s.user);
    out->visible = !r.s.visible || r.s.visible(r.s.user);
    pthread_mutex_lock(&g_lock);
    int i = find(r.id);  // (it may be gone, or have other choices, since)
    if (i >= 0) {
        const CeusSetting *s = &g_entries[i]->s;
        v = value_fix(s, v);
        text_copy(out->id, sizeof out->id, r.id);
        text_copy(out->label, sizeof out->label, s->label);
        text_copy(out->description, sizeof out->description, s->description);
        value_text(s, r.id, v, out->value_text, sizeof out->value_text);
        out->type = s->type, out->flags = s->flags, out->choice_count = s->choice_count;
        out->value = v, out->default_value = s->default_value;
        out->min = s->min, out->max = s->max, out->step = s->step;
        out->restart_pending = (s->flags & CEUS_SETTING_RESTART) && s->type != CEUS_SETTING_ACTION && !same(s, v, r.start);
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
