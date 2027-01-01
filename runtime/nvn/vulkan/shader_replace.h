// Single-shader replacement and post-translation GLSL rewrite system for the Vulkan backend.
// Supports:
//  - User file overrides: <dir>/<stage>_<hash>.glsl when CEUS_SHADER_REPLACE=1 (or CEUS_SHADER_REPLACE_DIR is set)
//  - Built-in exact-hash GLSL replacements registered by (stage, program_hash)
//  - Built-in / registered structured GLSL rewrites (e.g. soft shadow PCF + cascade-edge feathering)
//  - Optional GLSL dumping: CEUS_SHADER_DUMP=<dir>
//  - Hard kill switch: CEUS_SHADER_REPLACE=0 reverts 100% to original translated shaders
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum {
    SHADER_REPLACE_NONE = 0,
    SHADER_REPLACE_FILE = 1,     // loaded from <dir>/<stage>_<hash>.glsl
    SHADER_REPLACE_BUILTIN = 2,  // registered exact-hash GLSL replacement
    SHADER_REPLACE_REWRITE = 3,  // structured GLSL post-translation transform
} ShaderReplaceKind;

typedef struct {
    char *glsl;               // malloc'd replacement GLSL (caller frees), or NULL if untouched
    ShaderReplaceKind kind;
    char label[128];          // rule name or file path for diagnostics
    uint64_t cache_tag;       // non-zero salt mixed into SPIR-V cache key
} ShaderReplaceResult;

// Structured GLSL rewrite callback: returns malloc'd transformed GLSL, or NULL to leave unchanged.
typedef char *(*ShaderRewriteFn)(const char *src, int stage, uint64_t program_hash, void *userdata);

// Register the replacement hook with shaders.c (idempotent; also run automatically at startup).
void shader_replace_init(void);

// Re-read environment variables (for tests or runtime reconfiguration).
void shader_replace_reload_env(void);

// Clear dynamically registered hash replacements and custom rewrites (for unit tests).
void shader_replace_reset(void);

// Runtime control for the built-in soft shadow PCF + cascade-edge feathering rewrite.
// CEUS_SOFT_SHADOWS=0 or CEUS_SHADER_REPLACE=0 always takes precedence and forces it off.
void shader_replace_set_soft_shadows(bool enabled);
bool shader_replace_soft_shadows_enabled(void);

// Register a built-in full GLSL replacement for an exact (stage, program_hash).
bool shader_replace_register(int stage, uint64_t program_hash, const char *name, const char *glsl_src);

// Register a structured GLSL post-translation rewrite pass.
// stage_mask: bitmask of (1u << STAGE_*). program_hash: 0 matches any hash in stage_mask.
bool shader_replace_register_rewrite(uint32_t stage_mask, uint64_t program_hash, const char *name,
                                     ShaderRewriteFn fn, void *userdata);

// Apply the replacement / rewrite pipeline to a translated shader.
// If program_hash == 0, hashes (stage, src) with FNV-1a as a deterministic fallback key.
// Returns true if out->glsl is populated (caller must free(out->glsl)); false if untouched.
bool shader_replace_apply(const char *src, int stage, uint64_t program_hash, ShaderReplaceResult *out);

// Direct entry point for the built-in soft shadow GLSL rewrite (rotated Vogel disk PCF with
// screen-space interleaved gradient noise + cascade-edge filter-radius feathering).
// Returns malloc'd rewritten GLSL if the fragment shader samples a 2D / 2DArray shadow map, else NULL.
char *shader_replace_rewrite_soft_shadows(const char *src, int stage, float radius_texels, int taps,
                                          float cascade_blend_margin);

// Cache salt reflecting active replacement / soft-shadow configuration.
uint64_t shader_replace_cache_salt(void);

// Short stage name ("vs", "fs", "cs", etc.).
const char *shader_replace_stage_name(int stage);

// Deterministic 64-bit FNV-1a hash of (stage, src).
uint64_t shader_replace_hash_source(const char *src, int stage);
