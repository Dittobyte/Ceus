// Standalone unit test for runtime/crash_explain.c (incomplete-RomFS detection for Ceus and Link's Awakening).
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "crash_explain.c"

int g_game_is_la = 0;

bool plat_module_name(uint64_t pc, char *out, size_t n) {
    (void)pc;
    (void)out;
    (void)n;
    return false;
}

const char *rt_host_fn_name(uint64_t pc, uint64_t *offset) {
    (void)pc;
    (void)offset;
    return NULL;
}

int main(void) {
    char buf[1024];

    // 1. Ceus with 18,370 files (unpatched 1.0.0 dump) -> incomplete files message mentioning 18370 of 19095 and 1.1.1.
    g_game_is_la = 0;
    rt_romfs_files = 18370;
    rt_crash_explain(buf, sizeof buf, NULL);
    assert(strstr(buf, "Your game files are incomplete") != NULL);
    assert(strstr(buf, "18370 of the game's 19095 files") != NULL);
    assert(strstr(buf, "1.1.1 update") != NULL);

    // 2. Ceus with full 19,095 files (1.1.1) -> must NOT trigger incomplete-files message.
    g_game_is_la = 0;
    rt_romfs_files = 19095;
    rt_crash_explain(buf, sizeof buf, NULL);
    assert(strstr(buf, "Your game files are incomplete") == NULL);
    assert(strstr(buf, "stopped because of an error") != NULL);

    // 3. Ceus with unread RomFS (-1) -> must NOT trigger incomplete-files message.
    g_game_is_la = 0;
    rt_romfs_files = -1;
    rt_crash_explain(buf, sizeof buf, NULL);
    assert(strstr(buf, "Your game files are incomplete") == NULL);

    // 4. Link's Awakening with 3,000 files -> incomplete files message mentioning 3000 of 3836.
    g_game_is_la = 1;
    rt_romfs_files = 3000;
    rt_crash_explain(buf, sizeof buf, NULL);
    assert(strstr(buf, "Your game files are incomplete") != NULL);
    assert(strstr(buf, "3000 of the game's 3836 files") != NULL);

    // 5. Link's Awakening with full 3,836 files -> must NOT trigger incomplete-files message.
    g_game_is_la = 1;
    rt_romfs_files = 3836;
    rt_crash_explain(buf, sizeof buf, NULL);
    assert(strstr(buf, "Your game files are incomplete") == NULL);

    // An invalid index takes priority even when a previous mount counted every file.
    g_game_is_la = 0;
    rt_romfs_files = 19095;
    rt_fatal_msg("Invalid RomFS index: root unreachable (bucket=1 first=0x18)\n");
    rt_crash_explain(buf, sizeof buf, NULL);
    assert(strstr(buf, "couldn't read the game directory"));
    assert(strstr(buf, "Dittobyte Launcher") && strstr(buf, "1.1.1 update"));
    assert(strstr(buf, "saves"));
    g_game_is_la = 1;
    rt_crash_explain(buf, sizeof buf, NULL);
    assert(strstr(buf, "Dittobyte Launcher") && !strstr(buf, "1.1.1"));

    puts("test_crash_explain: all checks passed");
    return 0;
}
