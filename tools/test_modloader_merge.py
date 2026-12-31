"""The merge engine (modloader/src/cm_merge*.c): settings tables, messages and their labels, SARC archives, packs, text and any other
file; two and three mods, conflicts, equal changes, changes files, damaged files. All files are made here, no game data is used, and
they are read back with readers of this script's own.
CC and CFLAGS as usual (CFLAGS='-fsanitize=address,undefined -fno-sanitize-recover=all' where the compiler has it),
MODTOPIA_CORE: another folder with Modtopia's core. CM_FUZZ: how many times longer the damaged files' part runs."""
import os
from pathlib import Path
import random
import shlex
import struct
import subprocess
import sys
import tempfile
import tomllib

ROOT = Path(__file__).resolve().parent.parent
FILE, CHANGES, ORIGINAL, FINAL = 0, 1, -1, -2
TRUE = '\u3007'


def fnv(data):
    h = 0xcbf29ce484222645
    for c in data if isinstance(data, bytes) else data.encode():
        h = ((h ^ c) * 0x100000001b3) & (2**64 - 1)
    return h


# ---------------------------------------------------------------- the engine

def build(directory):
    cc = shlex.split(os.environ.get('CC', 'clang'))
    core = Path(os.environ.get('MODTOPIA_CORE', ROOT / 'modloader/core'))
    include = next(p for p in (core / 'include', core.parent / 'sdk/include') if p.is_dir())
    exe = Path(directory) / ('merge-test.exe' if os.name == 'nt' else 'merge-test')
    sources = sorted((ROOT / 'modloader/src').glob('cm_merge*.c')) + [core / 'src/mt_toml.c', core / 'src/mt_util.c', ROOT / 'tools/test_modloader_merge.c']
    subprocess.run(cc + ['-std=gnu11', '-O1', '-g', '-Wall', '-Wextra', '-DCM_TEST_FORCE', f'-I{ROOT / "modloader/src"}', f'-I{core / "src"}',
                         f'-I{include}', *shlex.split(os.environ.get('CFLAGS', '')), *map(str, sources), '-o', str(exe), '-lm',
                         *([] if os.name == 'nt' else ['-ldl', '-lpthread'])], check=True)
    subprocess.run(cc + ['-std=c++17', '-Wall', '-Wextra', '-pedantic', '-fsyntax-only', '-x', 'c++', str(ROOT / 'modloader/src/cm_merge.h')],
                   check=True, stderr=subprocess.DEVNULL)
    return exe


class Result:
    pass


class Engine:
    def __init__(self, exe):
        self.p = subprocess.Popen([str(exe)], stdin=subprocess.PIPE, stdout=subprocess.PIPE)

    @staticmethod
    def blob(v):
        if v is None:
            return b'\xff\xff\xff\xff'
        v = v.encode() if isinstance(v, str) else v
        return struct.pack('<I', len(v)) + v

    def job(self, path, original, mods, other=(), loose=(), unpack=False):
        """mods: (name, data) or (name, data, CHANGES). other: (who, path, data). loose: (mod, path, how many packs load before)"""
        out = [self.blob(path), self.blob(original), struct.pack('<I', len(mods))]
        for m in mods:
            out += [self.blob(m[0]), struct.pack('<I', m[2] if len(m) > 2 else CHANGES if isinstance(m[1], str) else FILE), self.blob(m[1])]
        out.append(struct.pack('<I', len(other)))
        for who, p, d in other:
            out += [struct.pack('<i', who), self.blob(p), self.blob(d)]
        out.append(struct.pack('<I', len(loose)))
        for mod, p, before in loose:
            out += [self.blob(mod), self.blob(p), struct.pack('<I', before)]
        return b''.join(out) + struct.pack('<I', unpack)

    def ask(self, data):
        self.p.stdin.write(data)
        self.p.stdin.flush()
        head = self.p.stdout.read(4)
        assert len(head) == 4, f'the engine stopped (exit code {self.p.wait()})'
        d = self.p.stdout.read(struct.unpack('<I', head)[0])
        at = 0

        def value():
            nonlocal at
            n = struct.unpack_from('<I', d, at)[0]
            at += 4
            if n == 0xffffffff:
                return None
            at += n
            return d[at - n:at]

        def number():
            nonlocal at
            at += 4
            return struct.unpack_from('<i', d, at - 4)[0]
        return value, number

    @staticmethod
    def messages(raw, r):
        out, at = [], 0
        while at < len(raw):
            n = struct.unpack_from('<I', raw, at)[0]
            out.append(raw[at + 4:at + 4 + n].decode())
            at += 4 + n
        rows = [out[i:i + 4] for i in range(0, len(out), 4)]
        r.conflicts = [(what, winner, loser) for k, what, winner, loser in rows if k == 'C']
        r.notes = [(mod, text) for k, mod, text, _ in rows if k == 'N']
        return r

    def merge(self, path, original, mods, **more):
        value, number = self.ask(b'M' + self.job(path, original, mods, **more))
        r = Result()
        r.code, r.data = number(), value()
        return self.messages(value(), r)

    def show(self, path, original, **more):
        value, number = self.ask(b'S' + self.job(path, original, [], **more))
        return value() if not number() else None

    def pack(self, path, original, mods, **more):
        value, number = self.ask(b'P' + self.job(path, original, mods, **more))
        r = Result()
        r.code, r.data = number(), value()
        if r.data is not None:
            r.ranges, r.replaced, r.added, r.hidden = number(), number(), number(), number()
        return self.messages(value(), r)

    def about(self, path, data=None):
        value, number = self.ask(b'Q' + self.blob(path) + self.blob(data))
        r = bool(number()), bool(number()), (value() or b'').decode() or None
        assert struct.unpack('<Q', value())[0] == fnv(path)
        return r

    def force(self, on):
        self.p.stdin.write(b'F' + struct.pack('<I', on))

    def fuzz(self, kind, rounds, seed, job):
        self.ask(b'Z' + kind + struct.pack('<II', rounds, seed) + job)

    def close(self):
        self.p.stdin.close()
        assert self.p.wait() == 0


# ---------------------------------------------------------------- settings tables

def config_make(rows, fields=7):
    """rows: (key, [values], min, max). Laid out like the game's: the first value's text right before the max, min and key"""
    b = bytearray(struct.pack('<IHHHHi', 12, 6, 8, 4, 0, 8))   # the root: one field
    b[8:16] = struct.pack('<HHi', 4, 0, 8)[:8]
    b = bytearray(struct.pack('<IHHH', 12, 6, 8, 4) + b'\0\0' + struct.pack('<iI', 8, 4) + struct.pack('<I', len(rows)))
    slots = len(b)
    b += bytes(4 * len(rows))

    def text(ref, s):
        while len(b) % 4:
            b.append(0)
        struct.pack_into('<I', b, ref, len(b) - ref)
        s = s.encode()
        b.extend(struct.pack('<I', len(s)) + s + b'\0')
    for i, (key, values, lo, hi) in enumerate(rows):
        b += bytes(-len(b) % 8)
        vt = len(b)
        b += struct.pack('<HH', 4 + 2 * fields, 40) + struct.pack('<7H', 4, 32, 8, 12, 16, 20, 24) + b'\x1c\0' * (fields - 7)
        b += bytes(-len(b) % 8)
        t = len(b)
        struct.pack_into('<I', b, slots + 4 * i, t - slots - 4 * i)
        b += struct.pack('<i', t - vt) + bytes(4) + struct.pack('<I', 2) + bytes(20) + struct.pack('<Q', fnv('group'))
        text(t + 24, '')
        b += bytes(-len(b) % 4)
        struct.pack_into('<I', b, t + 20, len(b) - t - 20)
        v = len(b)
        b += struct.pack('<I', len(values)) + bytes(4 * len(values))
        for k in range(len(values) - 1, -1, -1):
            text(v + 4 + 4 * k, values[k])
        text(t + 16, hi)
        text(t + 12, lo)
        text(t + 4, key)
    return bytes(b + bytes(-len(b) % 4))


def config_read(b):
    u32 = lambda o: struct.unpack_from('<I', b, o)[0]

    def field(t, i):
        v = t - struct.unpack_from('<i', b, t)[0]
        assert v % 2 == 0 and 0 < v < len(b)
        o = struct.unpack_from('<H', b, v + 4 + 2 * i)[0] if 4 + 2 * i < struct.unpack_from('<H', b, v)[0] else 0
        return t + o if o else 0

    def text(ref):
        if not ref:
            return ''
        o = ref + u32(ref)
        assert o % 4 == 0 and b[o + 4 + u32(o)] == 0
        return b[o + 4:o + 4 + u32(o)].decode()
    vec = lambda ref: [ref + u32(ref) + 4 + 4 * i for i in range(u32(ref + u32(ref)))] if ref else []
    out = []
    for slot in vec(field(u32(0), 0)):
        t = slot + u32(slot)
        assert t % 4 == 0 and field(t, 1) % 4 == 0
        out.append((text(field(t, 0)), [text(x) for x in vec(field(t, 5))], text(field(t, 3)), text(field(t, 4))))
        extra = struct.unpack_from('<Q', b, field(t, 1))[0], u32(field(t, 2)) if field(t, 2) else 0
        out[-1] += (extra,)
    return out


CONFIG = 'bin/misc/app_config/test_config.bin'


def test_config(e):
    rows = [('radius', ['40', '', ''], '1', '100'), ('far', ['5000', '', ''], '0.1', '100000'), ('on', [TRUE, '', ''], '', ''),
            ('pos', ['1', '2', '3'], '', ''), ('twice', ['7', '', ''], '', ''), ('twice', ['7', '', ''], '', ''), ('name', ['tree', '', ''], '', '')]
    base = config_make(rows)
    read = lambda data: [r[:4] for r in config_read(data)]

    def mod(change=None, more=(), order=None):
        new = [change.get(r[0], r) if change else r for r in rows]
        return config_make([(new[i][0], *new[i][1:]) for i in (order or range(len(new)))] + list(more))

    def expect(change, more=()):
        return [tuple(change.get(r[0], r)) for r in rows] + list(more)
    assert read(base) == rows and e.about(CONFIG, base) == (True, True, None)
    # nothing changed: the same bytes, also with several mods; one mod alone: its file
    a = mod({'radius': ('radius', ['60', '', ''], '1', '100')})
    b = mod({'far': ('far', ['9000', '', ''], '0.1', '100000')}, order=[6, 5, 4, 3, 2, 1, 0])
    for mods in ([], [('a', base)], [('a', base), ('b', base)], [('a', ''), ('b', '# nothing\n')]):
        r = e.merge(CONFIG, base, mods)
        assert r.code == 0 and r.data == base and not r.conflicts and not r.notes, mods
    assert e.merge(CONFIG, base, [('a', a)]).data == a and e.merge(CONFIG, base, [('x', base), ('a', a), ('c', a)]).data == a
    # two and three mods; a changed text is new at the end, the game's stays where it was (Ceus looks for it beside the key)
    change = {'radius': ('radius', ['60', '', ''], '1', '100'), 'far': ('far', ['9000', '', ''], '0.1', '100000')}
    r = e.merge(CONFIG, base, [('a', a), ('b', b)])
    assert read(r.data) == expect(change) and not r.conflicts and not r.notes
    at = base.index(b'radius')
    assert base[at - 28:at - 20] == b'\2\0\0\0' + b'40\0\0' and r.data[at - 28:at + 6] == base[at - 28:at + 6]
    assert [i for i in range(len(base)) if base[i] != r.data[i]] and len(r.data) > len(base)
    r = e.merge(CONFIG, base, [('a', a), ('b', b), ('c', 'on = false\npos = [1, 2.5]\nname = "a {b} \\"c\\" é"\n')])
    change |= {'on': ('on', ['', '', ''], '', ''), 'pos': ('pos', ['1', '2.5', '3'], '', ''), 'name': ('name', ['a {b} "c" é', '', ''], '', '')}
    assert read(r.data) == expect(change) and not r.conflicts and not r.notes
    # different places of one entry
    r = e.merge(CONFIG, base, [('a', 'pos = [9]'), ('b', mod({'pos': ('pos', ['1', '2', '8'], '', '5')}))])
    assert read(r.data) == expect({'pos': ('pos', ['9', '2', '8'], '', '5')}) and not r.conflicts
    # conflicts: the last wins; the same change twice is none; back to the game's value on purpose is one
    c = mod({'radius': ('radius', ['80', '', ''], '1', '100')})
    r = e.merge(CONFIG, base, [('a', a), ('b', b), ('c', c)])
    assert read(r.data)[0][1][0] == '80' and r.conflicts == [('radius', 'c', 'a')]
    assert e.merge(CONFIG, base, [('c', c), ('b', b), ('a', a)]).conflicts == [('radius', 'a', 'c')]
    r = e.merge(CONFIG, base, [('a', a), ('b', 'radius = 60'), ('c', 'far = 1')])
    assert read(r.data)[0][1][0] == '60' and not r.conflicts
    r = e.merge(CONFIG, base, [('a', a), ('b', 'radius = 40')])
    assert read(r.data) == rows and r.conflicts == [('radius', 'b', 'a')]
    r = e.merge(CONFIG, base, [('a', a), ('b', 'pos = [0, 5]'), ('a', 'radius = 61'), ('c', 'pos = [0, 6, 3]')])
    assert r.conflicts == [('pos (value 2)', 'c', 'b')] and read(r.data)[0][1][0] == '61'
    # numbers as the game has them
    r = e.merge(CONFIG, base, [('a', 'radius = 0.1\nfar = 1e3\npos = [-0.25, 1_000, 100.0]\nname = 0.00001\n')])
    assert [x[1] for x in read(r.data)] == [['0.1', '', ''], ['1000', '', ''], [TRUE, '', ''], ['-0.25', '1000', '100'], ['7', '', ''], ['7', '', ''], ['0.00001', '', '']]
    # a key that is there twice: a changes file means both, a file has its own for each
    r = e.merge(CONFIG, base, [('a', 'twice = 8')])
    assert [x[1][0] for x in read(r.data) if x[0] == 'twice'] == ['8', '8']
    two = config_make([*rows[:5], ('twice', ['9', '', ''], '', ''), rows[6]])
    r = e.merge(CONFIG, base, [('a', two), ('b', 'far = 2')])
    assert [x[1][0] for x in read(r.data) if x[0] == 'twice'] == ['7', '9']
    # new settings (an odd and an even number of them), the same from two mods, another number of values
    new, other = ('new_a', ['1', '', ''], '0', '9'), ('new_b', ['x', 'y'], '', '')
    r = e.merge(CONFIG, base, [('a', mod(more=[new])), ('b', b)])
    assert read(r.data) == expect({'far': change['far']}, [new]) and not r.conflicts
    r = e.merge(CONFIG, base, [('a', mod(more=[new])), ('b', mod(more=[other, new])), ('c', 'new_a = 5\nradius = 1')])
    assert read(r.data) == expect({'radius': ('radius', ['1', '', ''], '1', '100')}, [('new_a', ['5', '', ''], '0', '9'), other]) and r.conflicts == [('new_a', 'c', 'a')]
    assert config_read(r.data)[-1][4] == (fnv('group'), 2)
    r = e.merge(CONFIG, base, [('a', mod(more=[new])), ('b', mod({'far': ('far', ['1', '2'], '', '')}))])
    assert read(r.data) == expect({'far': ('far', ['1', '2'], '', '')}, [new])
    odd = config_make(rows, fields=8)
    r = e.merge(CONFIG, odd, [('a', mod(more=[new])), ('b', 'far = 3')])
    assert read(r.data) == expect({'far': ('far', ['3', '', ''], '0.1', '100000')}) and 'can\'t be added' in r.notes[0][1]
    # the game has no such file: the first mod's is the base
    r = e.merge(CONFIG, None, [('a', a), ('b', b), ('c', 'pos = 4')])
    assert read(r.data)[1][1][0] == '9000' and ('far', 'b', 'a') in r.conflicts and read(r.data)[3][1][0] == '4'
    assert e.merge(CONFIG, None, [('a', 'far = 1')]).code == -1 and e.merge(CONFIG, None, []).code == -1
    # what is wrong is said, the rest is used
    r = e.merge(CONFIG, base, [('a', 'fra = 1\nfar = 2\nradius = [1, 2, 3, 4]\non = {x = 1}\npos = 2030-01-01'), ('b', a[:300]), ('c', 'fra = 1\nfar = 2\nradius = [1, 2, 3, 4]\non = {x = 1}\n'),
                               ('d', '[' * 100000), ('e', b'name = "\0"', CHANGES), ('f', b'')])
    assert [n[0] for n in r.notes] == ['b', 'f', 'a', 'c', 'c', 'c', 'd', 'e'], r.notes
    assert read(r.data) == expect({'far': ('far', ['2', '', ''], '0.1', '100000'), 'radius': ('radius', ['1', '2', '3'], '1', '100')})
    assert '"fra" (line 1' in r.notes[3][1] and 'line 5' in r.notes[2][1] and 'brackets' in r.notes[6][1]
    # all values as a changes file: used as one, it changes nothing
    text = e.show(CONFIG, base).decode()
    assert '"far" = "5000"   # 0.1 to 100000\n"on" = true\n"pos" = ["1", "2", "3"]\n' in text
    assert e.merge(CONFIG, base, [('a', text)]).data == base
    e.force(1)
    assert e.merge(CONFIG, base, []).data == base
    e.force(0)
    e.config_job = e.job(CONFIG, base, [('a', mod(more=[new, other])), ('b', b), ('c', 'far = 1\nnew_a = "x"\npos = [1, 2]')])


# ---------------------------------------------------------------- messages

def units(text):
    """The text of the tests: a list of u16, or a str"""
    if isinstance(text, str):
        raw = text.encode('utf-16le', 'surrogatepass')
        return [*struct.unpack(f'<{len(raw) // 2}H', raw)]
    return list(text)


def dat_make(lines):
    """lines: (text, flags) or (text, flags, how many zeros at the end)"""
    body, at = bytearray(), 4 + 8 * len(lines)
    table = b''
    for i, (text, flags, *zeros) in enumerate(lines):
        u, key, raw = units(text) + [0] * (zeros[0] if zeros else 1), (0x7C89 + i * 0x2983) & 0xffff, b''
        for x in u:
            raw += struct.pack('<H', x ^ key)
            key = ((key << 3) | (key >> 13)) & 0xffff
        table += struct.pack('<IHH', at + len(body), len(u), flags)
        body += raw + bytes(-len(raw) % 4)
    size = 4 + len(table) + len(body)
    return struct.pack('<HHIII', 1, len(lines), size, 0, 16) + struct.pack('<I', size) + table + bytes(body)


def dat_read(b, zeros=False):
    one, n, size, seed, at = struct.unpack_from('<HHIII', b)
    assert (one, size, seed, at) == (1, len(b) - 16, 0, 16) and struct.unpack_from('<I', b, 16)[0] == size
    out, last = [], 4 + 8 * n
    for i in range(n):
        o, k, flags = struct.unpack_from('<IHH', b, 20 + 8 * i)
        assert o == last and k
        last = o + 2 * k + 2 * (k % 2)
        key, u = (0x7C89 + i * 0x2983) & 0xffff, []
        for x in struct.unpack_from(f'<{k}H', b, 16 + o):
            u.append(x ^ key)
            key = ((key << 3) | (key >> 13)) & 0xffff
        assert u[-1] == 0
        z = 0
        while z < k and u[k - 1 - z] == 0:
            z += 1
        out.append((u[:-1] if not zeros else u, flags))
    assert last == size
    return out


def tbl_make(labels, end='msg_max'):
    out = b'AHTB' + struct.pack('<I', len(labels) + 1)
    for s in [*labels, end]:
        out += struct.pack('<QH', fnv(s), len(s.encode()) + 1) + s.encode() + b'\0'
    return out


def tbl_read(b):
    assert b[:4] == b'AHTB'
    out, at = [], 8
    for _ in range(struct.unpack_from('<I', b, 4)[0]):
        h, n = struct.unpack_from('<QH', b, at)
        s = b[at + 10:at + 10 + n]
        assert s[-1] == 0 and h == fnv(s[:-1])
        out.append(s[:-1].decode())
        at += 10 + n
    assert at == len(b)
    return out


DAT, TBL = 'bin/message/English/common/test.dat', 'bin/message/English/common/test.tbl'


def messages(e, dat, tbl, mods, final=True):
    """Both files of a message pair, as the loader does it. mods: (name, dat, tbl) or (name, changes)"""
    changes = [(m[0], m[1]) for m in mods if isinstance(m[1], str)]
    in_dat = [(m[0], m[1]) for m in mods if m[1] is not None]
    in_tbl = [(m[0], m[1] if isinstance(m[1], str) else m[2]) for m in mods if isinstance(m[1], str) or m[2] is not None]
    r_tbl = e.merge(TBL, tbl, in_tbl)
    other = [(ORIGINAL, TBL, tbl)] + ([(FINAL, TBL, r_tbl.data)] if final else [])
    named = [m for m in mods if m[1] is not None]
    other += [(i, TBL, m[2]) for i, m in enumerate(named) if not isinstance(m[1], str)]
    r = e.merge(DAT, dat, in_dat, other=other)
    assert not r_tbl.conflicts and (changes or not r_tbl.notes)
    r.labels = tbl_read(r_tbl.data)
    r.text = {k: ''.join(map(chr, u)) for k, (u, _) in zip(r.labels, dat_read(r.data))}
    if final:
        assert len(r.labels) == len(dat_read(r.data)) + 1
    r.flags = {k: f for k, (_, f) in zip(r.labels, dat_read(r.data))}
    return r


def test_messages(e):
    labels = ['msg_00', 'msg_01', 'msg_02', 'msg_03', 'msg_04']
    code = [0x10, 2, 0xBE01, 0, 0x41]
    lines = [('Hello', 0), ([*code], 4), ('Ada\nBo', 1, 5), ('', 0), ([0x10, 2, 0xBDFF, 0], 512)]
    dat, tbl = dat_make(lines), tbl_make(labels)
    assert e.about(DAT, dat) == (True, True, TBL) and e.about(TBL, tbl) == (True, False, None)
    for name in ('grammar/English.dat', 'sort_string/jpn/x.dat'):
        assert e.about('bin/message/' + name, dat) == (False, False, None)

    def mod(change, names=labels, more=()):
        new = {k: v for k, v in zip(labels, lines)} | change
        return dat_make([new[k] for k in names] + [v for _, v in more]), tbl_make([*names, *(k for k, _ in more)])
    text = lambda change: {k: ''.join(map(chr, units(v[0]))) for k, v in ({k: v for k, v in zip(labels, lines)} | change).items()}
    fix = lambda t: t | {'msg_02': 'Ada\nBo' + '\0' * 4} if 'msg_02' in t and t['msg_02'] == 'Ada\nBo' else t
    a, b = {'msg_00': ('Hi', 0)}, {'msg_03': ('Something', 0), 'msg_01': ([*code, 0x42], 4)}
    e.force(1)
    r = messages(e, dat, tbl, [])
    assert r.data == dat
    e.force(0)
    assert e.merge(DAT, dat, [('a', dat)]).data == dat and e.merge(TBL, tbl, [('a', tbl)]).data == tbl
    r = messages(e, dat, tbl, [('a', *mod(a)), ('b', *mod(b))])
    assert r.text == fix(text(a | b)) and not r.conflicts and not r.notes and r.flags['msg_01'] == 4 and r.flags['msg_04'] == 512
    # another order and another size of the file: by label; without its .tbl and with the game's number of lines: by number
    r = messages(e, dat, tbl, [('a', *mod(a, names=labels[::-1])), ('b', *mod(b, names=labels[:4]))])
    assert r.text == fix(text(a | b)) and not r.conflicts and not r.notes
    r = messages(e, dat, tbl, [('a', mod(a)[0], None), ('b', mod(b)[0], None)])
    assert r.text == fix(text(a | b)) and not r.notes
    r = messages(e, dat, tbl, [('a', mod(a, names=labels[:2])[0], None), ('b', *mod(b))])
    assert r.text == fix(text(a | b)) and 'by their number' in r.notes[0][1]
    # one mod alone, its lines in another order: only usable as it is with its own labels
    d, t = mod(a, names=labels[::-1])
    assert messages(e, dat, tbl, [('a', d, t)]).data == d
    assert e.merge(DAT, dat, [('a', d)], other=[(ORIGINAL, TBL, tbl), (FINAL, TBL, tbl), (0, TBL, t)]).data != d
    # conflicts, equal changes, flags; ending zeros don't count
    r = messages(e, dat, tbl, [('a', *mod(a)), ('b', *mod(a | b)), ('c', *mod({'msg_00': ('Hey', 0)}))])
    assert r.text == fix(text({'msg_00': ('Hey', 0)} | b)) and r.conflicts == [('msg_00', 'c', 'a')]
    r = messages(e, dat, tbl, [('a', *mod(a | {'msg_02': ('Ada\nBo', 1, 1)})), ('b', *mod({'msg_02': ('Ada', 7)}))])
    assert r.text == text(a | {'msg_02': ('Ada', 7)}) and r.flags['msg_02'] == 7 and not r.conflicts
    # a changes file: codes, raw characters, braces, new lines, all of Unicode
    changes = 'msg_00 = "{{x} {0114 0000}\\n{=0007}é漢😀"\n"msg_03" = """\nTwo\r\nlines"""\nmsg_01 = "Go{BE01 0000}"\n'
    r = messages(e, dat, tbl, [('a', changes), ('b', *mod({'msg_04': ('End', 0)}))])
    want = units('{x} ') + [0x10, 2, 0x114, 0] + units('\n\7é漢😀')
    assert units(r.text['msg_00']) == want and r.text['msg_03'] == 'Two\nlines' and r.text['msg_04'] == 'End' and not r.notes
    assert units(r.text['msg_01']) == units('Go') + [0x10, 2, 0xBE01, 0] and r.flags['msg_01'] == 4 and r.flags['msg_04'] == 0
    # new labels: from a file and from changes files, behind the game's, before the end mark
    more = [('msg_new', ('New', 0)), ('msg_other', ('Other', 3))]
    r = messages(e, dat, tbl, [('a', *mod(a, more=more)), ('b', 'msg_01 = "B"\n[new]\nmsg_b = "Mine"\nmsg_new = "Newer"'), ('c', *mod(b, more=more[:1]))])
    assert r.labels == [*labels, 'msg_new', 'msg_other', 'msg_b', 'msg_max']
    assert r.text == fix(text(a | b)) | {'msg_new': 'New', 'msg_other': 'Other', 'msg_b': 'Mine'} and r.flags['msg_other'] == 3
    assert r.conflicts == [('msg_new', 'b', 'a'), ('msg_01', 'c', 'b'), ('msg_new', 'c', 'b')]
    r = messages(e, dat, tbl, [('b', '[new]\nmsg_b = "Mine"')], final=False)
    assert r.data == dat and 'can\'t be added' in r.notes[0][1]
    # what is wrong is said
    r = messages(e, dat, tbl, [('a', 'msg_9 = "x"\nmsg_00 = "{x}"\nmsg_01 = 5\nmsg_03 = "{0114"\nmsg_02 = "ok"\n[new]\nmsg_z = 1'), ('b', dat[:50], tbl)])
    assert r.text == text({'msg_02': ('ok', 1)}) and [n[0] for n in r.notes] == ['b'] + ['a'] * 5, r.notes
    r = e.merge(DAT, dat, [('a', 'msg_00 = "x"')])
    assert r.data == dat and 'labels' in r.notes[0][1]
    # shown as a changes file and used again: the same, also for every possible text
    rng = random.Random(5)
    odd = [([rng.choice([0x10, 0x10, 1, 2, 3, 0x7b, 0x7d, 0x22, 0x5c, 0xA, 0xD, 9, 0xD83D, 0xDE00, 0x41, 0x3042, 0, rng.randrange(1, 65536)]) for _ in range(rng.randrange(30))] + [0x41],
            rng.randrange(65536)) for _ in range(3000)]
    names = [f'l{i}' for i in range(len(odd))]
    big, big_tbl = dat_make(odd), tbl_make(names)
    shown = e.show(DAT, big, other=[(ORIGINAL, TBL, big_tbl)])
    empty = dat_make([('', flags) for _, flags in odd])
    r = e.merge(DAT, empty, [('a', shown, CHANGES)], other=[(ORIGINAL, TBL, big_tbl), (FINAL, TBL, big_tbl)])
    bare = lambda d: [(''.join(map(chr, u)).rstrip('\0'), flags) for u, flags in dat_read(d)]   # (a broken code may take in the end's zero)
    assert not r.notes and bare(r.data) == bare(big), r.notes[:3]
    m = [mod(a, more=more), mod(b, names=labels[::-1])]
    e.message_job = e.job(DAT, dat, [('a', m[0][0]), ('b', m[1][0]), ('c', changes + '[new]\nx = "{0114 0000}"')],
                          other=[(ORIGINAL, TBL, tbl), (FINAL, TBL, tbl_make([*labels, 'msg_new', 'msg_other', 'x'])), (0, TBL, m[0][1]), (1, TBL, m[1][1])])
    e.labels_job = e.job(TBL, tbl, [('a', m[0][1]), ('b', m[1][1]), ('c', '[new]\nx = "y"')])


# ---------------------------------------------------------------- SARC

def sarc_hash(name):
    h = 0
    for c in name.encode():
        h = (h * 101 + c) & 0xffffffff
    return h


def sarc_make(files, align=lambda name: 4096 if name.endswith('.bntx') else 16):
    """files: {name: bytes}, the data in this order"""
    names, nodes, pool, data = sorted(files, key=sarc_hash), {}, b'', bytearray()
    where = {}
    for n in names:
        where[n] = len(pool) // 4
        pool += n.encode() + b'\0'
        pool += bytes(-len(pool) % 4)
    head = 0x20 + 16 * len(names) + 8 + len(pool)
    start = head + -head % max([16, *map(align, names)])
    for n, d in files.items():
        data += bytes(-(start + len(data)) % align(n))
        nodes[n] = struct.pack('<IIII', sarc_hash(n), 0x01000000 | where[n], len(data), len(data) + len(d))
        data += d
    out = b'SARC' + struct.pack('<HHIIHH', 0x14, 0xFEFF, start + len(data), start, 0x100, 0)
    out += b'SFAT' + struct.pack('<HHI', 12, len(names), 101) + b''.join(nodes[n] for n in names) + b'SFNT' + struct.pack('<HH', 8, 0) + pool
    return out + bytes(start - len(out)) + bytes(data)


def sarc_read(d, align=None):
    size, start = struct.unpack_from('<II', d, 8)
    n = struct.unpack_from('<H', d, 0x1A)[0]
    assert d[:4] == b'SARC' and size == len(d)
    out, last, names = {}, -1, 0x20 + 16 * n + 8
    for i in range(n):
        h, attr, a, b = struct.unpack_from('<IIII', d, 0x20 + 16 * i)
        at = names + (attr & 0xffffff) * 4
        name = d[at:d.index(b'\0', at)].decode()
        assert h == sarc_hash(name) and h >= last and start + b <= len(d)
        if align:
            assert (start + a) % align(name) == 0, (name, start + a)
        last, out[name] = h, (start + a, d[start + a:start + b])
    return {k: v for k, (_, v) in sorted(out.items(), key=lambda x: x[1][0])}


ARC = 'bin/appli/test/bin/test.arc'


def test_sarc(e):
    rng = random.Random(1)
    align = lambda name: 4096 if name.endswith('.bntx') else 16
    files = {'blyt/a.bflyt': rng.randbytes(1000), 'anim/a.bflan': rng.randbytes(77), 'timg/t.bntx': rng.randbytes(5000), 'anim/b.bflan': rng.randbytes(64),
             'blyt/b.bflyt': rng.randbytes(3), 'x/list.txt': b'one\ntwo\nthree\nfour\n'}
    base = sarc_make(files)
    read = lambda data: sarc_read(data, align)
    assert read(base) == files and e.about(ARC, base) == (True, False, None)
    e.force(1)
    assert e.merge(ARC, base, []).data == base
    e.force(0)
    a, b = files | {'blyt/a.bflyt': rng.randbytes(9000)}, files | {'anim/a.bflan': b'', 'timg/t.bntx': rng.randbytes(9001), 'anim/new.bflan': b'new'}
    r = e.merge(ARC, base, [('a', sarc_make(a)), ('b', sarc_make(b))])
    assert read(r.data) == files | {'blyt/a.bflyt': a['blyt/a.bflyt']} | {k: b[k] for k in ('anim/a.bflan', 'timg/t.bntx', 'anim/new.bflan')} and not r.conflicts
    assert list(read(r.data))[:3] == list(files)[:3]
    # the same entry: merged again as a file of its kind, else the last one
    ma, mb = files | {'x/list.txt': b'ONE\ntwo\nthree\nfour\n'}, files | {'x/list.txt': b'one\ntwo\nthree\nfour\nfive\n', 'blyt/a.bflyt': b'zz'}
    r = e.merge(ARC, base, [('a', sarc_make(ma)), ('b', sarc_make(mb)), ('c', sarc_make(a))])
    assert read(r.data)['x/list.txt'] == b'ONE\ntwo\nthree\nfour\nfive\n' and r.conflicts == [('blyt/a.bflyt', 'c', 'b')]
    inner = {k: sarc_make({'q.bin': v}) for k, v in (('o', b'12345678'), ('a', b'x2345678'), ('b', b'1234567x'), ('c', b'y2345678'))}
    r = e.merge(ARC, sarc_make({'i.arc': inner['o']}), [(k, sarc_make({'i.arc': inner[k]})) for k in 'abc'])
    assert sarc_read(sarc_read(r.data)['i.arc'])['q.bin'] == b'y2345678' and r.conflicts == [('i.arc: q.bin', 'c', 'a'), ('i.arc: q.bin', 'c', 'b')]
    # a mod that lacks an entry doesn't remove it; no original; the same new entry twice
    r = e.merge(ARC, base, [('a', sarc_make({'anim/a.bflan': b'only'})), ('b', sarc_make(files | {'n': b'1'})), ('c', sarc_make(files | {'n': b'2'}))])
    assert read(r.data) == files | {'anim/a.bflan': b'only', 'n': b'2'} and r.conflicts == [('n', 'c', 'b')]
    r = e.merge(ARC, None, [('a', sarc_make({'f': b'1', 'g': b'1'})), ('b', sarc_make({'g': b'1', 'h': b'2'})), ('c', sarc_make({'f': b'333'}))])
    assert sarc_read(r.data) == {'f': b'333', 'g': b'1', 'h': b'2'} and r.conflicts == [('f', 'c', 'a')]
    r = e.merge(ARC, base, [('a', base[:3000]), ('b', sarc_make(a)), ('c', 'x = 1')])
    assert read(r.data) == a and [n[0] for n in r.notes] == ['a', 'c'] and 'don\'t work' in r.notes[1][1]
    e.sarc_job = e.job(ARC, base, [('a', sarc_make(ma)), ('b', sarc_make(b | {'x/list.txt': b'1\n'})), ('c', sarc_make(mb))])


# ---------------------------------------------------------------- packs

def pack_make(files, key=0, folders=None, stored=(), align=16):
    """files: {path: bytes}. The tests' packing is a XOR with `key`. One folder for each directory"""
    paths = list(files)
    dirs = {}
    for i, p in enumerate(paths):
        dirs.setdefault(p.rsplit('/', 1)[0] + '/', []).append((p.rsplit('/', 1)[1], i))
    n, nd = len(paths), len(dirs)
    head = 40 + 8 * nd
    records, at = b'', head + 8 * n
    spots = []
    for d, items in dirs.items():
        spots.append(at + len(records))
        records += struct.pack('<QII', fnv(d), len(items), 0xCC) + b''.join(struct.pack('<QII', fnv(x), i, 0xCC) for x, i in items)
    entries = at + len(records)
    data, table = bytearray(), b''
    start = entries + 24 * n
    start += -start % align
    for p in paths:
        raw = files[p]
        packed = raw if p in stored else bytes([key]) + bytes(x ^ key for x in raw)
        data += bytes(-len(data) % align)
        table += struct.pack('<HHIIIQ', 0 if p in stored else 9, 3, len(raw), len(packed), 0xCC, start + len(data))
        data += packed
    out = b'GFLXPACK' + struct.pack('<IIIIQQ', 0x1000, 0, n, nd, entries, head) + struct.pack(f'<{nd}Q', *spots)
    out += b''.join(struct.pack('<Q', fnv(p)) for p in paths) + records + table
    data += bytes(-len(data) % 16)
    return out + bytes(start - len(out)) + bytes(data)


def pack_read(b, names):
    """{path: bytes, or None where the game opens the loose file}"""
    magic, _, _, n, nd, entries, hashes = struct.unpack_from('<8sIIIIQQ', b)
    known, out, order = {fnv(p): p for p in names}, {}, []
    for i in range(n):
        level, kind, size, packed, _, at = struct.unpack_from('<HHIIIQ', b, entries + 24 * i)
        h = struct.unpack_from('<Q', b, hashes + 8 * i)[0]
        c = b[at:at + packed]
        assert len(c) == packed
        order.append(known[h])
        out[known[h]] = None if not size and packed > 1 else c[:size] if not level else bytes(x ^ c[0] for x in c[1:size + 1])
    listed = {}
    for i in range(nd):
        at = struct.unpack_from('<Q', b, 40 + 8 * i)[0]
        h, k, _ = struct.unpack_from('<QII', b, at)
        for j in range(k):
            x, number, _ = struct.unpack_from('<QII', b, at + 16 + 16 * j)
            path = order[number]
            assert fnv(path.rsplit('/', 1)[1]) == x and fnv(path.rsplit('/', 1)[0] + '/') == h
            listed[number] = 1
    assert len(listed) == n, 'folder records'
    return out


PACK = 'bin/archive/test.gfpak'


def test_pack(e):
    rng = random.Random(2)
    files = {f'bin/{"abc"[i % 3]}/f{i}.bin': rng.randbytes(rng.choice([1, 15, 16, 17, 300, 5000])) for i in range(40)}
    paths = list(files)
    base = pack_make(files, 5)
    read = lambda data, more=(): pack_read(data, [*paths, *more])
    assert read(base) == files
    r = e.pack(PACK, base, [])
    assert r.data == base and r.ranges == 2 and (r.replaced, r.added, r.hidden) == (0, 0, 0)
    assert e.pack(PACK, base, [('a', base), ('b', base)]).data == base
    a, b = files | {paths[3]: rng.randbytes(9000), paths[7]: b'small'}, files | {paths[8]: b'', paths[39]: rng.randbytes(20)}
    r = e.pack(PACK, base, [('a', pack_make(a, 5)), ('b', pack_make(b, 5))])
    assert read(r.data) == a | {paths[8]: b'', paths[39]: b[paths[39]]} and r.replaced == 4 and not r.conflicts and not r.notes
    # conflicts and equal changes
    c = files | {paths[3]: a[paths[3]], paths[7]: b'other'}
    r = e.pack(PACK, base, [('a', pack_make(a, 5)), ('b', pack_make(b, 5)), ('c', pack_make(c, 5))])
    assert read(r.data)[paths[7]] == b'other' and r.conflicts == [(f'file {fnv(paths[7]):016x}', 'c', 'a')]
    # files served loose: only the unpacked size changes
    r = e.pack(PACK, base, [], loose=[('m', paths[5], 0), ('m', 'bin/not/here', 0)])
    assert read(r.data) == files | {paths[5]: None} and r.hidden == 1 and sum(x != y for x, y in zip(r.data, base)) <= 4 and len(r.data) == len(base)
    # ... with packs before and after
    A = pack_make(a, 5)
    r = e.pack(PACK, base, [('a', A)], loose=[('m', paths[3], 1), ('m', paths[4], 1)])
    assert read(r.data) == a | {paths[3]: None, paths[4]: None} and r.conflicts == [(f'file {fnv(paths[3]):016x}', 'm', 'a')]
    r = e.pack(PACK, base, [('a', A)], loose=[('m', paths[3], 0), ('m', paths[4], 0), ('a', paths[7], 0)])
    assert read(r.data) == a | {paths[4]: None} and r.conflicts == [(f'file {fnv(paths[3]):016x}', 'a', 'm')]
    # new files, in a known folder and a new one, from two mods
    new = {'bin/a/new.bin': b'new' * 9, 'bin/z/new.bin': b'z', 'bin/y/new.bin': b'y' * 40}
    r = e.pack(PACK, base, [('a', pack_make(files | {k: new[k] for k in list(new)[:2]}, 5)), ('b', pack_make(b | {k: new[k] for k in list(new)[1:]}, 5))])
    assert read(r.data, new) == b | new and r.added == 3 and not r.conflicts and not r.notes
    again = e.pack(PACK, r.data, [('c', A)])                # (a pack with its tables at the end is one too)
    assert read(again.data, new) == a | {k: again_v for k, again_v in (files | new).items() if k not in a} | {k: a[k] for k in a}
    # no original
    r = e.pack(PACK, None, [('a', A), ('b', pack_make(b, 5))])
    assert read(r.data)[paths[39]] == b[paths[39]] and r.conflicts and e.pack(PACK, None, []).code == -1
    # packed again as a whole: without a way to unpack, its files give way; with one, only what is different counts
    small = files | {paths[1]: bytes(len(files[paths[1]])), paths[9]: b'9' * 77}
    R = pack_make(small, 9)
    mine = files | {paths[1]: b'mine', paths[2]: b'mine', paths[9]: b'mine'}
    r = e.pack(PACK, base, [('m', pack_make(mine, 5)), ('r', R)])
    assert read(r.data) == small | {paths[1]: b'mine', paths[2]: b'mine'} and r.conflicts == [(f'file {fnv(paths[9]):016x}', 'r', 'm')]
    assert len(r.notes) == 1 and r.notes[0][0] == 'r' and 'single files' in r.notes[0][1]
    r = e.pack(PACK, base, [('r', R), ('m', pack_make(mine, 5))])
    assert read(r.data) == small | {paths[1]: b'mine', paths[2]: b'mine', paths[9]: b'mine'} and len(r.conflicts) == 1
    r = e.pack(PACK, base, [('m', pack_make(mine, 5)), ('r', R)], unpack=True)
    assert read(r.data) == small | {paths[2]: b'mine'} and len(r.conflicts) == 2 and r.replaced == 3 and '2 of its 40' in r.notes[0][1]
    r = e.pack(PACK, base, [('r', R)], loose=[('m', paths[4], 0), ('m', paths[9], 0)], unpack=True)
    assert read(r.data) == small | {paths[4]: None} and len(r.conflicts) == 1
    r = e.pack(PACK, base, [('r', pack_make(files, 0, stored=paths))], unpack=True)
    assert r.data == base and '0 of its 40' in r.notes[0][1]
    # damaged ones are left out
    r = e.pack(PACK, base, [('x', A[:700]), ('y', b'nothing'), ('a', A), ('z', b'')])
    assert read(r.data) == a and [n[0] for n in r.notes] == ['x', 'y', 'z']
    assert e.pack(PACK, b'not a pack' * 9, [('a', A)]).code == -1
    e.pack_jobs = [e.job(PACK, base, [('a', pack_make(files | new, 5)), ('b', R), ('c', pack_make(b | {'bin/q/q': b'q'}, 5))], loose=[('m', paths[4], 1)], unpack=u) for u in (False, True)]


# ---------------------------------------------------------------- text and everything else

def test_other(e):
    path = 'bin/test/list.json'
    base = b''.join(b'line %d\n' % i for i in range(50))
    edit = lambda *changes: base if not changes else edit(*changes[:-1]).replace(*changes[-1])
    a, b = edit((b'line 3\n', b'line three\nand more\n')), edit((b'line 20\n', b''), (b'line 49\n', b'line 49\nend'))
    r = e.merge(path, base, [('a', a), ('b', b)])
    assert r.data == edit((b'line 3\n', b'line three\nand more\n'), (b'line 20\n', b''), (b'line 49\n', b'line 49\nend')) and not r.conflicts
    r = e.merge(path, base, [('a', a), ('b', b), ('c', edit((b'line 3\n', b'line three\nand more\n'), (b'line 30\n', b'x\n')))])
    assert not r.conflicts and b'x\nline 31' in r.data and b'line 20\n' not in r.data
    # the same line: the last file as a whole, then the next one with it
    c, d = edit((b'line 3\n', b'line 3!\n')), edit((b'line 40\n', b'40\n'))
    r = e.merge(path, base, [('a', a), ('b', b), ('c', c), ('d', d)])
    assert r.data == edit((b'line 3\n', b'line 3!\n'), (b'line 40\n', b'40\n')) and r.conflicts == [('the whole file', 'c', 'a'), ('the whole file', 'c', 'b')]
    assert e.merge(path, base, [('a', base + b'x\n'), ('b', base + b'y\n')]).data == base + b'y\n'
    r = e.merge(path, None, [('a', a), ('b', b)])
    assert r.data == b and r.conflicts == [('the whole file', 'b', 'a')] and e.merge(path, None, [('a', a)]).data == a
    # against difflib: any two sets of lines, the changes of one mod on top of nothing are that mod's text
    rng = random.Random(3)
    e.force(1)
    for i in range(300):
        x, y = (b''.join(rng.choice([b'a\n', b'b\n', b'c\n', b'\n']) for _ in range(rng.randrange(40))) + rng.choice([b'', b'end']) for _ in 'xy')
        r = e.merge('a.txt', x, [('m', y)])
        assert r.data == y, (x, y, r.data)
    big = b''.join(b'%d\n' % rng.randrange(10**6) for _ in range(20000)), b''.join(b'%d\n' % rng.randrange(10**6) for _ in range(20000))
    assert e.merge('a.txt', big[0], [('m', big[1])]).data == big[1]
    e.force(0)

    # any file: the same size and different places; a number of 4 bytes is one thing
    path = 'bin/test/thing.bin'
    base = rng.randbytes(1001)
    put = lambda d, at, s: d[:at] + s + d[at + len(s):]
    a, b = put(base, 8, b'AAAA'), put(put(base, 400, b'BBBBBBBB'), 1000, b'#' if base[1000:] != b'#' else b'!')
    r = e.merge(path, base, [('a', a), ('b', b)])
    assert r.data == put(b, 8, b'AAAA') and not r.conflicts
    c = put(put(base, 404, b'BBBB'), 700, b'CCCC')
    r = e.merge(path, base, [('a', a), ('b', b), ('c', c)])
    assert r.data == put(put(b, 8, b'AAAA'), 700, b'CCCC') and not r.conflicts
    d = put(put(base, 400, b'DD'), 900, b'DDDD')
    r = e.merge(path, base, [('a', a), ('b', b), ('d', d), ('c', put(base, 100, b'CCCC'))])
    assert r.data == put(d, 100, b'CCCC') and r.conflicts == [('the whole file', 'd', 'a'), ('the whole file', 'd', 'b')]
    r = e.merge(path, base, [('a', a), ('b', b'short'), ('c', b)])
    assert r.data == b and r.conflicts == [('the whole file', 'b', 'a'), ('the whole file', 'c', 'b')]
    r = e.merge(path, base, [('a', b'short'), ('b', b'short'), ('c', 'x = 1')])
    assert r.data == b'short' and not r.conflicts and r.notes[0][0] == 'c'
    assert e.merge(path, b'', [('a', b'')]).data == b'' and e.merge(path, b'', [('a', b'x'), ('b', b'')]).data == b'x'
    assert e.about(path, base) == (False, False, None)
    e.other_jobs = [e.job(path, base, [('a', a), ('b', b), ('c', d)]), e.job('a.txt', big[0][:3000], [('a', big[0][:2900]), ('b', big[0][100:3000] + b'x')])]


def test_examples(e):
    """The changes files of modloader/examples, on files made here with the names they use"""
    found = 0
    for root in (ROOT / 'modloader/examples').glob('*/changes'):
        for f in root.rglob('*.toml'):
            path, text = f.relative_to(root).as_posix()[:-5], f.read_text(encoding='utf-8')
            names = tomllib.loads(text)
            assert e.about(path)[1], path
            if '/app_config/' in path:
                r = e.merge(path, config_make([(k, ['x', '', ''], '', '') for k in names]), [('m', text)])
                assert not r.notes and all(x[1][0] != 'x' for x in config_read(r.data)), (path, r.notes)
                found += 1
    assert found


def main():
    with tempfile.TemporaryDirectory() as directory:
        e = Engine(build(directory))
        try:
            run(e)
        finally:
            e.p.kill()                                      # (a failed test: its folder can go only then)
            e.p.wait()
    print('PASS: merge engine')


def run(e):
    test_config(e)
    test_messages(e)
    test_sarc(e)
    test_pack(e)
    test_other(e)
    test_examples(e)
    jobs = [(b'M', e.config_job, 6000), (b'M', e.message_job, 6000), (b'M', e.labels_job, 4000), (b'M', e.sarc_job, 2500), *((b'P', j, 2500) for j in e.pack_jobs),
            *((b'M', j, 1500) for j in e.other_jobs), (b'S', e.config_job, 2000), (b'S', e.message_job, 2000)]
    times = float(os.environ.get('CM_FUZZ', 1))
    for i, (kind, job, rounds) in enumerate(jobs):
        e.fuzz(kind, int(rounds * times), 1000 + i if times == 1 else random.randrange(2**31), job)
    test_other(e)                                           # (still alive, and still right)
    e.close()


if __name__ == '__main__':
    main()
