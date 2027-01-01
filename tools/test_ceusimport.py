#!/usr/bin/env python3
"""End-to-end CLI tests for tools/ceusimport (Issue #93).

Builds tools/ceusimport/ceusimport.csproj, verifies zero build warnings, and
exercises real invocations of the built binary against synthetic temporary
Switch packages (PFS0/NSP, NSZ with NCZ headers, and corrupt XCI/NSP files).
"""

from __future__ import annotations

import hashlib
import os
import re
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parent.parent
CSPROJ = REPO_ROOT / "tools" / "ceusimport" / "ceusimport.csproj"
BIN_DLL = REPO_ROOT / "tools" / "ceusimport" / "bin" / "Debug" / "net8.0" / "ceusimport.dll"

ARCEUS_BASE_TID = 0x01001F5010DFA000
ARCEUS_UPDATE_TID = 0x01001F5010DFA800
ZA_BASE_TID = 0x0100F43008C44000

# Synthetic 32-byte header_key (not a real console key).
SYNTHETIC_HEADER_KEY = bytes(range(0x10, 0x30))


# ---------------------------------------------------------------------------
# Minimal pure-Python AES-128 + Nintendo XTS (for synthetic NCA3 headers)
# ---------------------------------------------------------------------------

_SBOX = [
    0x63, 0x7C, 0x77, 0x7B, 0xF2, 0x6B, 0x6F, 0xC5, 0x30, 0x01, 0x67, 0x2B, 0xFE, 0xD7, 0xAB, 0x76,
    0xCA, 0x82, 0xC9, 0x7D, 0xFA, 0x59, 0x47, 0xF0, 0xAD, 0xD4, 0xA2, 0xAF, 0x9C, 0xA4, 0x72, 0xC0,
    0xB7, 0xFD, 0x93, 0x26, 0x36, 0x3F, 0xF7, 0xCC, 0x34, 0xA5, 0xE5, 0xF1, 0x71, 0xD8, 0x31, 0x15,
    0x04, 0xC7, 0x23, 0xC3, 0x18, 0x96, 0x05, 0x9A, 0x07, 0x12, 0x80, 0xE2, 0xEB, 0x27, 0xB2, 0x75,
    0x09, 0x83, 0x2C, 0x1A, 0x1B, 0x6E, 0x5A, 0xA0, 0x52, 0x3B, 0xD6, 0xB3, 0x29, 0xE3, 0x2F, 0x84,
    0x53, 0xD1, 0x00, 0xED, 0x20, 0xFC, 0xB1, 0x5B, 0x6A, 0xCB, 0xBE, 0x39, 0x4A, 0x4C, 0x58, 0xCF,
    0xD0, 0xEF, 0xAA, 0xFB, 0x43, 0x4D, 0x33, 0x85, 0x45, 0xF9, 0x02, 0x7F, 0x50, 0x3C, 0x9F, 0xA8,
    0x51, 0xA3, 0x40, 0x8F, 0x92, 0x9D, 0x38, 0xF5, 0xBC, 0xB6, 0xDA, 0x21, 0x10, 0xFF, 0xF3, 0xD2,
    0xCD, 0x0C, 0x13, 0xEC, 0x5F, 0x97, 0x44, 0x17, 0xC4, 0xA7, 0x7E, 0x3D, 0x64, 0x5D, 0x19, 0x73,
    0x60, 0x81, 0x4F, 0xDC, 0x22, 0x2A, 0x90, 0x88, 0x46, 0xEE, 0xB8, 0x14, 0xDE, 0x5E, 0x0B, 0xDB,
    0xE0, 0x32, 0x3A, 0x0A, 0x49, 0x06, 0x24, 0x5C, 0xC2, 0xD3, 0xAC, 0x62, 0x91, 0x95, 0xE4, 0x79,
    0xE7, 0xC8, 0x37, 0x6D, 0x8D, 0xD5, 0x4E, 0xA9, 0x6C, 0x56, 0xF4, 0xEA, 0x65, 0x7A, 0xAE, 0x08,
    0xBA, 0x78, 0x25, 0x2E, 0x1C, 0xA6, 0xB4, 0xC6, 0xE8, 0xDD, 0x74, 0x1F, 0x4B, 0xBD, 0x8B, 0x8A,
    0x70, 0x3E, 0xB5, 0x66, 0x48, 0x03, 0xF6, 0x0E, 0x61, 0x35, 0x57, 0xB9, 0x86, 0xC1, 0x1D, 0x9E,
    0xE1, 0xF8, 0x98, 0x11, 0x69, 0xD9, 0x8E, 0x94, 0x9B, 0x1E, 0x87, 0xE9, 0xCE, 0x55, 0x28, 0xDF,
    0x8C, 0xA1, 0x89, 0x0D, 0xBF, 0xE6, 0x42, 0x68, 0x41, 0x99, 0x2D, 0x0F, 0xB0, 0x54, 0xBB, 0x16,
]

_RCON = [0x01, 0x02, 0x04, 0x08, 0x10, 0x20, 0x40, 0x80, 0x1B, 0x36]


def _xtime(a: int) -> int:
    return ((a << 1) ^ 0x1B) & 0xFF if (a & 0x80) else (a << 1) & 0xFF


def _aes128_expand_key(key: bytes) -> list[list[int]]:
    w = [list(key[i : i + 4]) for i in range(0, 16, 4)]
    for i in range(4, 44):
        temp = list(w[i - 1])
        if i % 4 == 0:
            temp = [_SBOX[temp[1]] ^ _RCON[i // 4 - 1], _SBOX[temp[2]], _SBOX[temp[3]], _SBOX[temp[0]]]
        w.append([w[i - 4][j] ^ temp[j] for j in range(4)])
    return [w[i] + w[i + 1] + w[i + 2] + w[i + 3] for i in range(0, 44, 4)]


def _aes128_encrypt_block(block: bytes, round_keys: list[list[int]]) -> bytes:
    s = [block[i] ^ round_keys[0][i] for i in range(16)]
    for rnd in range(1, 11):
        s = [_SBOX[b] for b in s]
        s = [
            s[0], s[5], s[10], s[15],
            s[4], s[9], s[14], s[3],
            s[8], s[13], s[2], s[7],
            s[12], s[1], s[6], s[11],
        ]
        if rnd != 10:
            for c in range(0, 16, 4):
                a0, a1, a2, a3 = s[c], s[c + 1], s[c + 2], s[c + 3]
                t = a0 ^ a1 ^ a2 ^ a3
                s[c] ^= t ^ _xtime(a0 ^ a1)
                s[c + 1] ^= t ^ _xtime(a1 ^ a2)
                s[c + 2] ^= t ^ _xtime(a2 ^ a3)
                s[c + 3] ^= t ^ _xtime(a3 ^ a0)
        rk = round_keys[rnd]
        s = [s[i] ^ rk[i] for i in range(16)]
    return bytes(s)


def _xts_encrypt_nintendo(data: bytes, key: bytes, sector_size: int = 0x200) -> bytes:
    rk_data = _aes128_expand_key(key[:16])
    rk_tweak = _aes128_expand_key(key[16:32])
    out = bytearray(len(data))
    for sector_idx in range(len(data) // sector_size):
        tweak_in = struct.pack(">QQ", 0, sector_idx)
        tweak = bytearray(_aes128_encrypt_block(tweak_in, rk_tweak))
        base = sector_idx * sector_size
        for off in range(0, sector_size, 16):
            blk = bytes(data[base + off + i] ^ tweak[i] for i in range(16))
            enc = _aes128_encrypt_block(blk, rk_data)
            for i in range(16):
                out[base + off + i] = enc[i] ^ tweak[i]
            # Multiply tweak by x in GF(2^128) (little-endian byte order)
            carry = 0
            for i in range(16):
                new_carry = (tweak[i] >> 7) & 1
                tweak[i] = ((tweak[i] << 1) | carry) & 0xFF
                carry = new_carry
            if carry:
                tweak[0] ^= 0x87
    return bytes(out)


# ---------------------------------------------------------------------------
# Synthetic Switch PFS0 / NCA3 / NCZ builders
# ---------------------------------------------------------------------------

def build_pfs0(entries: list[tuple[str, bytes]]) -> bytes:
    names = [name.encode("utf-8") + b"\x00" for name, _ in entries]
    str_offsets: list[int] = []
    str_table = bytearray()
    for n in names:
        str_offsets.append(len(str_table))
        str_table.extend(n)
    # Pad string table to 16-byte alignment
    pad = (-len(str_table)) & 0xF
    str_table.extend(b"\x00" * pad)

    header = bytearray(struct.pack("<4sIII", b"PFS0", len(entries), len(str_table), 0))
    data_offset = 0
    for (_, content), str_off in zip(entries, str_offsets):
        header.extend(struct.pack("<QQII", data_offset, len(content), str_off, 0))
        data_offset += len(content)
    header.extend(str_table)
    for _, content in entries:
        header.extend(content)
    return bytes(header)


def build_synthetic_program_nca(
    title_id: int,
    header_key: bytes,
    exefs_main: bytes,
    romfs_payload: bytes,
) -> bytes:
    """Build a minimal valid NCA3 Program with unencrypted ExeFS (PFS0) and RomFS sections."""
    exefs_pfs0 = build_pfs0([("main", exefs_main)])
    sec0_body_size = ((len(exefs_pfs0) + 0x1FF) // 0x200) * 0x200
    sec0_data = (b"\x00" * 0x200) + exefs_pfs0.ljust(sec0_body_size, b"\x00")
    sec1_body_size = ((len(romfs_payload) + 0x1FF) // 0x200) * 0x200
    sec1_data = (b"\x00" * 0x200) + romfs_payload.ljust(sec1_body_size, b"\x00")

    sec0_start = 0x4000 // 0x200  # 0x20
    sec0_end = sec0_start + (len(sec0_data) // 0x200)
    sec1_start = sec0_end
    sec1_end = sec1_start + (len(sec1_data) // 0x200)
    nca_size = sec1_end * 0x200

    hdr = bytearray(0xC00)
    hdr[0x200:0x204] = b"NCA3"
    hdr[0x204] = 0  # DistributionType: Download
    hdr[0x205] = 0  # ContentType: Program
    hdr[0x206] = 0  # KeyGeneration1
    hdr[0x207] = 0  # KeyAreaKeyIndex
    struct.pack_into("<Q", hdr, 0x208, nca_size)
    struct.pack_into("<Q", hdr, 0x210, title_id)

    # Section 0 entry (Code / ExeFS)
    struct.pack_into("<IIII", hdr, 0x240, sec0_start, sec0_end, 1, 0)
    # Section 1 entry (Data / RomFS)
    struct.pack_into("<IIII", hdr, 0x250, sec1_start, sec1_end, 1, 0)

    # FsHeader 0 (at 0x400): Version=2, FormatType=Pfs0 (1), HashType=Sha256 (2), EncryptionType=None (1)
    struct.pack_into("<HBBB", hdr, 0x400, 2, 1, 2, 1)
    struct.pack_into("<IIQQQQ", hdr, 0x400 + 0x28, 0x1000, 2, 0, 0x20, 0x200, len(exefs_pfs0))
    # FsHeader 1 (at 0x600): Version=2, FormatType=RomFs (0), HashType=Sha256 (2), EncryptionType=None (1)
    struct.pack_into("<HBBB", hdr, 0x600, 2, 0, 2, 1)
    struct.pack_into("<IIQQQQ", hdr, 0x600 + 0x28, 0x1000, 2, 0, 0x20, 0x200, len(romfs_payload))

    # SHA-256 hashes of FsHeaders 0 and 1 at 0x280 and 0x2A0
    hdr[0x280:0x2A0] = hashlib.sha256(hdr[0x400:0x600]).digest()
    hdr[0x2A0:0x2C0] = hashlib.sha256(hdr[0x600:0x800]).digest()

    enc_hdr = _xts_encrypt_nintendo(bytes(hdr), header_key)
    full_hdr = enc_hdr.ljust(0x4000, b"\x00")
    return full_hdr + sec0_data + sec1_data


def build_synthetic_ncz_with_corrupt_body(title_id: int, header_key: bytes) -> bytes:
    """Build a 0x4000-byte encrypted NCA3 header followed by a truncated/invalid NCZ body."""
    nca = build_synthetic_program_nca(title_id, header_key, b"x", b"y")
    return nca[:0x4000] + b"NOT_A_VALID_NCZ_BODY"


def write_prod_keys(path: Path, header_key: bytes | None = SYNTHETIC_HEADER_KEY) -> None:
    if header_key is None:
        path.write_text("# empty keys\n", encoding="utf-8")
    else:
        path.write_text(f"header_key = {header_key.hex()}\n", encoding="utf-8")


# ---------------------------------------------------------------------------
# Runner helpers
# ---------------------------------------------------------------------------

def build_ceusimport() -> None:
    res = subprocess.run(
        ["dotnet", "build", str(CSPROJ)],
        cwd=REPO_ROOT,
        capture_output=True,
        text=True,
        check=False,
    )
    out = res.stdout + res.stderr
    assert res.returncode == 0, f"dotnet build failed:\n{out}"
    m = re.search(r"(\d+)\s+Warning\(s\)", out)
    assert m is not None and int(m.group(1)) == 0, f"Expected 0 build warnings:\n{out}"
    assert BIN_DLL.exists(), f"Expected built binary at {BIN_DLL}"


def run_ceusimport(*args: str) -> subprocess.CompletedProcess[str]:
    env = os.environ.copy()
    env["DOTNET_ROLL_FORWARD"] = "Major"
    return subprocess.run(
        ["dotnet", str(BIN_DLL), *args],
        cwd=REPO_ROOT,
        capture_output=True,
        text=True,
        encoding="utf-8",
        errors="replace",
        env=env,
        check=False,
    )


def last_line(text: str) -> str:
    lines = [ln for ln in text.splitlines() if ln.strip()]
    return lines[-1] if lines else ""


# ---------------------------------------------------------------------------
# Tests
# ---------------------------------------------------------------------------

def test_missing_args() -> None:
    res = run_ceusimport()
    assert res.returncode == 1, f"expected exit 1, got {res.returncode}"
    assert last_line(res.stdout).startswith("error: usage:"), res.stdout


def test_bad_prod_keys() -> None:
    with tempfile.TemporaryDirectory() as tmp:
        d = Path(tmp)
        keys = d / "prod.keys"
        write_prod_keys(keys, header_key=None)
        dummy = d / "dummy.nsp"
        dummy.write_bytes(b"garbage")
        res = run_ceusimport(str(keys), str(d / "out"), str(dummy))
        assert res.returncode == 1, res.stdout
        assert "has no header_key" in last_line(res.stdout), res.stdout


def test_damaged_unrelated_xci_only() -> None:
    with tempfile.TemporaryDirectory() as tmp:
        d = Path(tmp)
        keys = d / "prod.keys"
        write_prod_keys(keys)
        broken = d / "other_broken.xci"
        broken.write_bytes(b"\x00" * 0x100 + b"HEAD" + b"\x00" * 0x40)
        res = run_ceusimport(str(keys), str(d / "out"), str(broken))
        assert res.returncode == 1, res.stdout
        assert "skipping other_broken.xci:" in res.stdout, res.stdout
        err = last_line(res.stdout)
        assert err.startswith("error: "), res.stdout
        assert "other_broken.xci" in err, err
        assert "Arceus" in err, err
        assert "Z-A" not in res.stdout, res.stdout


def test_za_only_fails_and_mentions_only_arceus() -> None:
    with tempfile.TemporaryDirectory() as tmp:
        d = Path(tmp)
        keys = d / "prod.keys"
        write_prod_keys(keys)
        za_nca = build_synthetic_program_nca(ZA_BASE_TID, SYNTHETIC_HEADER_KEY, b"ZA_MAIN", b"ZA_ROMFS")
        za_nsp = d / "za_base.nsp"
        za_nsp.write_bytes(build_pfs0([("za.nca", za_nca)]))
        res = run_ceusimport(str(keys), str(d / "out"), str(za_nsp))
        assert res.returncode == 1, res.stdout
        err = last_line(res.stdout)
        assert "Arceus" in err, err
        assert "Z-A" not in res.stdout, res.stdout


def test_picks_arceus_over_za_and_skips_unrelated_damaged_and_ncz() -> None:
    with tempfile.TemporaryDirectory() as tmp:
        d = Path(tmp)
        keys = d / "prod.keys"
        write_prod_keys(keys)

        za_nca = build_synthetic_program_nca(ZA_BASE_TID, SYNTHETIC_HEADER_KEY, b"ZA_MAIN", b"ZA_ROMFS")
        za_nsp = d / "za_base.nsp"
        za_nsp.write_bytes(build_pfs0([("za.nca", za_nca)]))

        # Unrelated .nsz with a valid Z-A NCA header but corrupt NCZ body:
        # header peeking must skip expanding it rather than failing.
        za_ncz = build_synthetic_ncz_with_corrupt_body(ZA_BASE_TID, SYNTHETIC_HEADER_KEY)
        za_nsz = d / "za_corrupt_body.nsz"
        za_nsz.write_bytes(build_pfs0([("za.ncz", za_ncz)]))

        broken_xci = d / "other_broken.xci"
        broken_xci.write_bytes(b"not a valid switch package")

        arceus_nca = build_synthetic_program_nca(
            ARCEUS_BASE_TID, SYNTHETIC_HEADER_KEY, b"ARCEUS_MAIN_BIN", b"ARCEUS_ROMFS_DATA"
        )
        arceus_nsp = d / "arceus_base.nsp"
        arceus_nsp.write_bytes(build_pfs0([("arceus.nca", arceus_nca)]))

        out_dir = d / "out"
        res = run_ceusimport(
            str(keys),
            str(out_dir),
            str(za_nsp),
            str(za_nsz),
            str(broken_xci),
            str(arceus_nsp),
        )
        assert res.returncode == 0, f"expected exit 0, got {res.returncode}:\n{res.stdout}\n{res.stderr}"
        assert "skipping other_broken.xci:" in res.stdout, res.stdout
        assert "skipping za_corrupt_body.nsz:" not in res.stdout, res.stdout
        assert (out_dir / "exefs" / "main").read_bytes() == b"ARCEUS_MAIN_BIN"
        assert (out_dir / "romfs.bin").read_bytes().startswith(b"ARCEUS_ROMFS_DATA")


def test_damaged_arceus_update_by_filename_fails() -> None:
    with tempfile.TemporaryDirectory() as tmp:
        d = Path(tmp)
        keys = d / "prod.keys"
        write_prod_keys(keys)

        arceus_nca = build_synthetic_program_nca(
            ARCEUS_BASE_TID, SYNTHETIC_HEADER_KEY, b"ARCEUS_MAIN", b"ARCEUS_ROMFS"
        )
        arceus_nsp = d / "arceus_base.nsp"
        arceus_nsp.write_bytes(build_pfs0([("arceus.nca", arceus_nca)]))

        broken_upd = d / "arceus_update_01001f5010dfa800_broken.nsp"
        broken_upd.write_bytes(b"truncated update")

        res = run_ceusimport(str(keys), str(d / "out"), str(arceus_nsp), str(broken_upd))
        assert res.returncode == 1, f"expected exit 1, got {res.returncode}:\n{res.stdout}"
        assert "skipping arceus_update_01001f5010dfa800_broken.nsp:" in res.stdout, res.stdout
        err = last_line(res.stdout)
        assert err.startswith("error: "), res.stdout
        assert "arceus_update_01001f5010dfa800_broken.nsp" in err, err
        assert "update" in err.lower(), err


def test_damaged_arceus_update_by_peeked_ncz_tid_fails() -> None:
    with tempfile.TemporaryDirectory() as tmp:
        d = Path(tmp)
        keys = d / "prod.keys"
        write_prod_keys(keys)

        arceus_nca = build_synthetic_program_nca(
            ARCEUS_BASE_TID, SYNTHETIC_HEADER_KEY, b"ARCEUS_MAIN", b"ARCEUS_ROMFS"
        )
        arceus_nsp = d / "arceus_base.nsp"
        arceus_nsp.write_bytes(build_pfs0([("arceus.nca", arceus_nca)]))

        # Generic filename, but NCZ header carries Arceus update title ID (01001F5010DFA800)
        upd_ncz = build_synthetic_ncz_with_corrupt_body(ARCEUS_UPDATE_TID, SYNTHETIC_HEADER_KEY)
        generic_nsz = d / "pkg_generic.nsz"
        generic_nsz.write_bytes(build_pfs0([("upd.ncz", upd_ncz)]))

        res = run_ceusimport(str(keys), str(d / "out"), str(arceus_nsp), str(generic_nsz))
        assert res.returncode == 1, f"expected exit 1, got {res.returncode}:\n{res.stdout}"
        assert "skipping pkg_generic.nsz:" in res.stdout, res.stdout
        err = last_line(res.stdout)
        assert err.startswith("error: "), res.stdout
        assert "pkg_generic.nsz" in err, err
        assert "update" in err.lower(), err


def main() -> int:
    tests = [
        ("build_ceusimport", build_ceusimport),
        ("test_missing_args", test_missing_args),
        ("test_bad_prod_keys", test_bad_prod_keys),
        ("test_damaged_unrelated_xci_only", test_damaged_unrelated_xci_only),
        ("test_za_only_fails_and_mentions_only_arceus", test_za_only_fails_and_mentions_only_arceus),
        ("test_picks_arceus_over_za_and_skips_unrelated_damaged_and_ncz", test_picks_arceus_over_za_and_skips_unrelated_damaged_and_ncz),
        ("test_damaged_arceus_update_by_filename_fails", test_damaged_arceus_update_by_filename_fails),
        ("test_damaged_arceus_update_by_peeked_ncz_tid_fails", test_damaged_arceus_update_by_peeked_ncz_tid_fails),
    ]
    for name, fn in tests:
        fn()
        print(f"PASS {name}")
    print(f"All {len(tests)} tests passed.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
