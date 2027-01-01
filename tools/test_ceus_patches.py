"""Unit tests for tools/ceus_patches.py (fail-fast patch-site verification and C emission)."""
from pathlib import Path
import struct
import sys
from types import SimpleNamespace

sys.path.insert(0, str(Path(__file__).resolve().parent))

from ceus_patches import (
    PLA_BUILDS,
    CeusPatchMismatch,
    ceus_patches,
    verify_ceus_patches,
)

MAIN_BASE = 0x7000000000
PLA_111_BUILD = 'aee8f150dda1b5a8'

EXPECTED_WORDS = {
    0x7002aa2780: 0x34000168,  # _ceus_60fps
    0x700277bde0: 0x72a03f89,  # _ceus_frame_dt_init
    0x7002783050: 0xf862d902,  # _ceus_frame_dt_step
    0x7000cc3658: 0xf2e80809,  # _ceus_dynres_budget
    0x7002a8d734: 0xa9005a95,  # _ceus_crash_guard_store1
    0x7002a8d750: 0xf9401aa8,  # _ceus_crash_guard_null_check
    0x7002a8d754: 0xa9014e88,  # _ceus_crash_guard_store2
    0x7002994e20: 0xbd423e60,  # _ceus_proj_aspect (a - 12)
    0x7002994e24: 0x1e2c1001,  # _ceus_proj_aspect (a - 8)
    0x7002994e28: 0x1e210800,  # _ceus_proj_aspect (a - 4)
    0x7002994e2c: 0xbd424268,  # _ceus_proj_aspect (a)
}

EXPECTED_SNIPPETS = {
    0x7002aa2780: (
        '{ extern _Bool rt_ceus_is_60fps(void); '
        'if (rt_ceus_is_60fps() || (c->x[8] & 0xffffffff) == 0) { goto L_7002aa27ac; } }'
        '  /* 0x7002aa2780: 60fps unlocked pacing for PLA 1.1.1 */'
    ),
    0x700277bde0: (
        '{ extern uint64_t rt_ceus_frame_dt_ns(uint32_t slot, uint64_t default_ns); '
        'c->x[9] = rt_ceus_frame_dt_ns(0, 0x01fca056ull); }'
        '  /* 0x700277bde0: PLA frame clock init delta-time (ns) */'
    ),
    0x7002783050: (
        '{ extern uint64_t rt_ceus_frame_dt_ns(uint32_t slot, uint64_t default_ns); '
        'uint64_t ea = c->x[8] + ((int64_t)(int32_t)c->x[2] << 3); '
        'c->x[2] = rt_ceus_frame_dt_ns((uint32_t)c->x[1], LD64(ea)); }'
        '  /* 0x7002783050: PLA dynamic frame delta-time (ns) */'
    ),
    0x7000cc3658: (
        '{ extern _Bool rt_ceus_is_60fps(void); '
        'c->x[9] = (c->x[9] & 0xffffffffffffull) | ((rt_ceus_is_60fps() ? 0x4030ull : 0x4040ull) << 48); }'
        '  /* 0x7000cc3658: PLA dynamic resolution frame budget (16.67ms at 60fps, 33.33ms at 30fps) */'
    ),
    0x7002a8d734: (
        'if (c->x[20]) { ST64(c->x[20], c->x[21]); ST64(c->x[20] + 8, c->x[22]); }'
        '  /* 0x7002a8d734: null guard for stp x21, x22, [x20] */'
    ),
    0x7002a8d750: (
        'c->x[8] = c->x[21] ? LD64(c->x[21] + 0x30) : 0;'
        '  /* 0x7002a8d750: null guard for ldr x8, [x21, #0x30] */'
    ),
    0x7002a8d754: (
        'if (c->x[20]) { ST64(c->x[20] + 0x10, c->x[8]); ST64(c->x[20] + 0x18, c->x[19]); }'
        '  /* 0x7002a8d754: null guard for stp x8, x19, [x20, #0x10] */'
    ),
    0x7002994e2c: (
        '{ extern float rt_ceus_proj_aspect(float, float *); float a_, h_; '
        'memcpy(&a_, (const void *)(uintptr_t)(c->x[19] + 0x240), 4); memcpy(&h_, &c->v[0], 4); '
        'a_ = rt_ceus_proj_aspect(a_, &h_); '
        'c->v[8] = 0; memcpy(&c->v[8], &a_, 4); c->v[0] = 0; memcpy(&c->v[0], &h_, 4); }'
        '  /* 0x7002994e2c: ldr s8, [x19, #0x240] (camera aspect; s0 = fovy / 2) */'
    ),
}


def make_synthetic_nso():
    size = max(addr - MAIN_BASE for addr in EXPECTED_WORDS) + 16
    buf = bytearray(size)
    for addr, word in EXPECTED_WORDS.items():
        struct.pack_into('<I', buf, addr - MAIN_BASE, word)
    return SimpleNamespace(image=buf)


def main():
    assert PLA_BUILDS.get(PLA_111_BUILD) == '1.1.1'

    # 1. Valid synthetic NSO image passes verification and emits exact expected C snippets.
    nso = make_synthetic_nso()
    patches = ceus_patches(PLA_111_BUILD)
    assert set(patches) == set(EXPECTED_SNIPPETS)
    verify_ceus_patches(nso, MAIN_BASE, PLA_111_BUILD)
    verify_ceus_patches(nso, MAIN_BASE, PLA_111_BUILD.upper())

    gen = SimpleNamespace(nso=nso, base=MAIN_BASE)
    for addr, expected_c in EXPECTED_SNIPPETS.items():
        emitted = patches[addr](gen, addr)
        assert emitted == expected_c, f'Mismatch at {addr:#x}:\n  got:  {emitted}\n  want: {expected_c}'

    # 2. Corrupt _ceus_frame_dt_init with Issue #64's exact word (0x97fa69be) -> CeusPatchMismatch.
    bad_nso = make_synthetic_nso()
    struct.pack_into('<I', bad_nso.image, 0x700277bde0 - MAIN_BASE, 0x97fa69be)
    try:
        verify_ceus_patches(bad_nso, MAIN_BASE, PLA_111_BUILD)
    except CeusPatchMismatch as exc:
        msg = str(exc)
        assert '_ceus_frame_dt_init' in msg, msg
        assert '0x97fa69be' in msg, msg
        assert '0x72a03f89' in msg, msg
        assert 'unmodified' in msg and '1.1.1' in msg, msg
    else:
        raise AssertionError('Expected CeusPatchMismatch for corrupted _ceus_frame_dt_init')

    # 3. Corrupt a preceding context word of _ceus_proj_aspect -> CeusPatchMismatch.
    bad_ctx_nso = make_synthetic_nso()
    struct.pack_into('<I', bad_ctx_nso.image, 0x7002994e20 - MAIN_BASE, 0xd503201f)
    try:
        verify_ceus_patches(bad_ctx_nso, MAIN_BASE, PLA_111_BUILD)
    except CeusPatchMismatch as exc:
        msg = str(exc)
        assert '_ceus_proj_aspect' in msg, msg
        assert '0xd503201f' in msg, msg
    else:
        raise AssertionError('Expected CeusPatchMismatch for corrupted _ceus_proj_aspect context')

    # 4. Out-of-bounds / truncated NSO image -> CeusPatchMismatch.
    short_nso = SimpleNamespace(image=bytearray(64))
    try:
        verify_ceus_patches(short_nso, MAIN_BASE, PLA_111_BUILD)
    except CeusPatchMismatch as exc:
        msg = str(exc)
        assert 'outside' in msg and '1.1.1' in msg, msg
    else:
        raise AssertionError('Expected CeusPatchMismatch for out-of-bounds image')

    # 5. Unknown build ID -> empty patch map and verify_ceus_patches is a no-op.
    assert ceus_patches('0000000000000000') == {}
    verify_ceus_patches(short_nso, MAIN_BASE, '0000000000000000')

    print('test_ceus_patches: all checks passed')


if __name__ == '__main__':
    main()
