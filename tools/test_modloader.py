"""The Ceus Mod Loader inside Ceus (runtime/modloader_host.c, services/fs.c, modloader/): which library is used, the list of
game files (replaced, new, inside packs, merged, Ceus's own layers), draw distance, settings, code mods (allowed or held, hooks,
memory, a mod that stops the game), a reboot, many threads. The game image and the mods are made here; no game data is used.
CC and CFLAGS as usual."""
import os
from pathlib import Path
import re
import shlex
import shutil
import struct
import subprocess
import tempfile
import zipfile

import test_modloader_merge as make  # (files in the game's formats)

ROOT = Path(__file__).resolve().parent.parent
CC = shlex.split(os.environ.get('CC', 'clang')) + shlex.split(os.environ.get('CFLAGS', ''))
WINDOWS = os.name == 'nt'
LIB = 'ceus-modloader.dll' if WINDOWS else 'libceus-modloader.so'
MOD_LIB = 'bin/windows-x64/mod.dll' if WINDOWS else 'bin/linux-x64/mod.so'
VERSION = (ROOT / 'modloader/VERSION').read_text().strip()
SO = ['-shared'] + ([] if WINDOWS else ['-fPIC'])


# ---------------------------------------------------------------- the game image, written and read as the game does

def name_hash(parent, name):
    h = parent ^ 123456789
    for c in name.encode():
        h = ((h >> 5) | (h << 27)) & 0xFFFFFFFF ^ c
    return h


NONE = 0xFFFFFFFF


def romfs_make(files):
    pad = lambda s: s + bytes(-len(s) % 4)
    dirs = {''}
    for p in files:
        parts = p.split('/')[:-1]
        dirs |= {'/'.join(parts[:i]) for i in range(1, len(parts) + 1)}
    dirs, paths = sorted(dirs), sorted(files)
    at, dir_at, file_at = 0, {}, {}
    for d in dirs:
        dir_at[d] = at
        at += 0x18 + len(pad(d.rsplit('/', 1)[-1].encode()))
    dir_size, at = at, 0
    for p in paths:
        file_at[p] = at
        at += 0x20 + len(pad(p.rsplit('/', 1)[-1].encode()))
    file_size = at
    parent = lambda p: p.rsplit('/', 1)[0] if '/' in p else ''
    under = lambda items, d: [x for x in items if x and parent(x) == d]
    after = lambda items, x, table: next((table[y] for y in under(items, parent(x)) if y > x), NONE)
    first = lambda items, d, table: next((table[y] for y in under(items, d)), NONE)
    dir_hash, file_hash, dmeta, fmeta, data = [NONE] * 3, [NONE] * 5, b'', b'', b''
    for d in dirs:
        name = d.rsplit('/', 1)[-1]
        up = dir_at[parent(d)]
        b = name_hash(up, name) % len(dir_hash)
        dmeta += struct.pack('<6I', up, after(dirs, d, dir_at) if d else NONE, first(dirs, d, dir_at), first(paths, d, file_at), dir_hash[b], len(name)) + pad(name.encode())
        dir_hash[b] = dir_at[d]
    for p in paths:
        name = p.rsplit('/', 1)[-1]
        up = dir_at[parent(p)]
        b = name_hash(up, name) % len(file_hash)
        data += bytes(-len(data) % 16)
        fmeta += struct.pack('<IIQQII', up, after(paths, p, file_at), len(data), len(files[p]), file_hash[b], len(name)) + pad(name.encode())
        file_hash[b] = file_at[p]
        data += files[p]
    assert len(dmeta) == dir_size and len(fmeta) == file_size
    start = 0x200
    data += bytes(-len(data) % 16)
    tables = [struct.pack(f'<{len(dir_hash)}I', *dir_hash), dmeta, struct.pack(f'<{len(file_hash)}I', *file_hash), fmeta]
    head, at = [0x50], start + len(data)
    for t in tables:
        head += [at, len(t)]
        at += len(t)
    return struct.pack('<10Q', *head, start).ljust(start, b'\0') + data + b''.join(tables)


def romfs_read(image):
    """{path: bytes}: every file is found through its folder's list and, like the game does it, through the hash tables"""
    h = struct.unpack_from('<10Q', image)
    table = lambda i: image[h[i]:h[i] + h[i + 1]]
    dir_hash, dmeta, file_hash, fmeta = table(1), table(3), table(5), table(7)
    out = {}

    def by_hash(buckets, meta, parent, name, size):
        n = len(buckets) // 4
        at = struct.unpack_from('<I', buckets, 4 * (name_hash(parent, name) % n))[0]
        while at != NONE:
            up, nxt, k = struct.unpack_from('<I', meta, at)[0], *struct.unpack_from('<II', meta, at + size - 8)
            if up == parent and meta[at + size:at + size + k].decode() == name:
                return at
            at = nxt
        raise AssertionError(f'{name} is not in the hash table')

    def walk(at, path):
        _, _, child, file, _, _ = struct.unpack_from('<6I', dmeta, at)
        while child != NONE:
            up, following, _, _, _, k = struct.unpack_from('<6I', dmeta, child)
            name = dmeta[child + 0x18:child + 0x18 + k].decode()
            assert up == at and by_hash(dir_hash, dmeta, at, name, 0x18) == child
            walk(child, path + name + '/')
            child = following
        while file != NONE:
            up, following, off, size, _, k = struct.unpack_from('<IIQQII', fmeta, file)
            name = fmeta[file + 0x20:file + 0x20 + k].decode()
            assert up == at and by_hash(file_hash, fmeta, at, name, 0x20) == file and path + name not in out
            out[path + name] = image[h[9] + off:h[9] + off + size]
            assert len(out[path + name]) == size
            file = following
    walk(0, '')
    return out


def pack_index(packs):
    """bin/archive/archive_contents.bin: {pack path: [file paths]}"""
    b = bytearray(struct.pack('<I', 12) + struct.pack('<HHH', 6, 8, 4) + b'\0\0' + struct.pack('<iI', 8, 4) + struct.pack('<I', len(packs)))
    slots = len(b)
    b += bytes(4 * len(packs))
    for i, (pack, files) in enumerate(packs.items()):
        b += bytes(-len(b) % 8)
        vt = len(b)
        b += struct.pack('<HHHH', 8, 24, 8, 16)
        t = len(b)
        struct.pack_into('<I', b, slots + 4 * i, t - slots - 4 * i)
        b += struct.pack('<iIQII', t - vt, 0, make.fnv(pack), 12, 0) + bytes(4) + struct.pack('<I', len(files))
        b += b''.join(struct.pack('<Q', make.fnv(f)) for f in files)
        assert struct.unpack_from('<I', b, t + 28)[0] == len(files)
    return bytes(b)


# ---------------------------------------------------------------- the game's files

FCC, CONFIG = 'bin/misc/app_config/field_common_config.bin', 'bin/misc/app_config/player_config.bin'
PACK, PACK2 = 'bin/archive/field/things.gfpak', 'bin/archive/common.gfpak'
field = [('kOther', ['40', '1'], '0', '9'), ('kArea00NpcPokeLoadRadius', ['40', '7'], '0', '999'), ('kArea00NpcLoadRadius', ['60', '7'], '0', '999'),
         ('kTreeVisibleDistance', ['100', '200'], '0', '999'), ('kLast', ['3', '4'], '0', '9')]
player = [('kSpeed', ['1.0', '1'], '0', '9'), ('kJump', ['2', '2'], '0', '9'), ('kLife', ['5', '5'], '0', '9')]
packed = {f'bin/things/t{i}.bin': bytes([i]) * (100 + 40 * i) for i in range(6)} | {'bin/things/config/inside_config.bin': b'not one'}
common = {'bin/common/c.bin': b'common' * 9, 'bin/things/t3.bin': bytes([3]) * 220}
stored = lambda files: make.pack_make(files, stored=list(files))
GAME = {'bin/misc/plain.txt': b'plain text', 'bin/misc/other.dat': bytes(range(256)) * 9, 'top.bin': b'top', FCC: make.config_make(field), CONFIG: make.config_make(player),
        PACK: stored(packed), PACK2: stored(common)}
INDEX = {'bin/archive/archive_contents.bin': pack_index({PACK: packed, PACK2: common, 'bin/archive/gone.gfpak': ['bin/gone']})}


class Pc:
    """A folder with Ceus's data, the program and a mods folder"""
    def __init__(self, directory, exe, lib, game=None):
        self.dir, self.exe = Path(directory), exe
        shutil.rmtree(self.dir, ignore_errors=True)
        (self.dir / 'program/modloader').mkdir(parents=True)
        (self.dir / 'mods').mkdir()
        (self.dir / 'game.bin').write_bytes(romfs_make(GAME | INDEX if game is None else game))
        if lib:
            self.library('program/modloader', lib, VERSION)

    def library(self, folder, lib, version):
        d = self.dir / folder
        d.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(lib, d / LIB) if isinstance(lib, Path) else (d / LIB).write_bytes(lib)
        (d / 'VERSION').write_text(version + '\n')

    def put(self, path, data):
        p = self.dir / 'mods' / path
        p.parent.mkdir(parents=True, exist_ok=True)
        p.write_bytes(data.encode() if isinstance(data, str) else data)

    def text(self, path):
        return (self.dir / path).read_text(encoding='utf-8')

    def run(self, *commands, code=0, **env):
        e = {k: v for k, v in os.environ.items() if not k.startswith('CEUS_')}
        r = subprocess.run([str(self.exe), *commands], cwd=self.dir, env=e | {'CEUS_SETTINGS': str(self.dir / 'ceus.ini')} | env, capture_output=True,
                           encoding='utf-8', timeout=120)
        assert r.returncode == code, (commands, r.returncode, r.stdout[-1500:], r.stderr[-3000:])
        self.log, self.out = r.stderr, r.stdout
        self.rows = {l.split('|')[0][4:]: l.split('|')[1:] for l in r.stdout.splitlines() if l.startswith('ROW ')}
        return self

    def files(self, *commands, **env):
        self.run(*commands, 'image=image', **env)
        return romfs_read((self.dir / 'image').read_bytes())

    def said(self, *lines):
        for l in lines:
            assert l in self.log, f'not in the log: {l}\n{self.log}'
        return self

    def calls(self):
        return [int(l.split()[1]) for l in self.out.splitlines() if l.startswith('CALL ')]


def differ(files, expect):
    base = GAME | INDEX
    changed = {p for p in files.keys() | base.keys() if files.get(p) != base.get(p)}
    assert changed == set(expect), changed ^ set(expect)
    for p, data in expect.items():
        assert data is None or files[p] == data, p


def manifest(id, extra='', name=None, version='1.0.0'):
    return f'id = "{id}"\nname = "{name or id.title()}"\nversion = "{version}"\n{extra}'


# ---------------------------------------------------------------- the parts

def test_library(new, lib, odd):
    pc = new(b'not a library')
    base = GAME | INDEX
    # without mods nothing is loaded and nothing changes, also with only the loader's own files and folders that are off
    for f in (None, 'mods.toml', '.loader/x', '_off/romfs/top.bin'):
        if f:
            pc.put(f, '')
        assert pc.files() == base and 'ACTIVE 0' in pc.out and '[loader]' not in pc.log and '[fs] mod' not in pc.log
    shutil.rmtree(pc.dir / 'mods')
    assert pc.files() == base and '[loader]' not in pc.log
    # no library that works: game starts without mods and the log says so clearly
    pc.put('a/romfs/top.bin', 'a')
    pc.put('b/romfs/top.bin', 'b')
    pc.put('b/romfs/bin/new/x.bin', 'x')
    assert pc.files() == base and 'ACTIVE 0' in pc.out
    pc.said("is not used: it can't be loaded", 'mod loader missing or unusable: starting without mods', '[mods] on: none')
    assert pc.files(CEUS_MODLOADER='0') == base and 'ACTIVE 0' in pc.out
    pc.said('mod loader disabled (CEUS_MODLOADER=0): starting without mods', '[mods] on: none')
    # Ceus's own internal overlays still work even without the mod loader
    seed = pc.dir / 'seed'
    pc.put('../seed/romfs/top.bin', 'seed')
    differ(pc.files(CEUS_MODLOADER='0', TEST_SEED=str(seed)), {'top.bin': b'seed'})
    shutil.rmtree(seed)
    # the newer version is used; the same version: Ceus's own; one that doesn't work: the other one
    pc.library('program/modloader', lib, '1.9.0')
    for version, mine in ('1.10.0', True), ('1.9.0', False), ('1.8.9', False), ('2', True), ('nonsense', False):
        pc.library('modloader', lib, version)
        differ(pc.files(), {'top.bin': b'b', 'bin/new/x.bin': b'x'})
        pc.said(f'Ceus Mod Loader {VERSION} ({"from the data folder" if mine else "the one that came with Ceus"})')
        assert str(pc.dir) not in pc.log and str(lib.parent) not in pc.log
    for bad, why in (b'MZ broken', "it can't be loaded"), (odd, 'it is made for another version of Ceus'):
        pc.library('modloader', bad, '9.0')
        pc.run().said(f'{LIB} (from the data folder) is not used: {why}', '(the one that came with Ceus)')
        assert str(pc.dir) not in pc.log
    (pc.dir / 'program/modloader' / LIB).unlink()
    pc.library('modloader', lib, '0.0.1')
    pc.run().said('(from the data folder)')
    pc.run(CEUS_MODLOADER=str(lib)).said(f'({LIB})')
    assert str(lib.parent) not in pc.log
    pc.run(CEUS_MODLOADER=str(pc.dir / 'nope' / 'nothing.dll')).said("nothing.dll: it can't be loaded", 'mod loader missing or unusable: starting without mods', '[mods] on: none')
    assert str(pc.dir) not in pc.log
    # loader messages shorten host paths to start at the mods / config folder
    pc.put('mods.toml', 'broken = [\n')
    pc.run().said(f'mods{os.sep}mods.toml:')
    assert str(pc.dir) not in pc.log
    (pc.dir / 'mods/mods.toml').unlink()
    # another mods folder, with its settings beside it
    other = pc.dir / 'elsewhere'
    pc.put('../elsewhere/mods/c/romfs/top.bin', 'c')
    differ(pc.files(CEUS_MODS_DIR=str(other / 'mods')), {'top.bin': b'c'})
    assert (other / 'mods/mods.toml').is_file()


def test_files(new, lib):
    pc = new(lib)
    speed = make.config_make([('kSpeed', ['3.5', '1'], '0', '9')] + player[1:])
    life = make.config_make(player[:2] + [('kLife', ['9', '5'], '0', '9')])
    # loose files: replaced, new (in new folders too), empty; the last mod in the order wins
    pc.put('mods.toml', 'order = ["fs-alpha", "beta"]\n')
    pc.put('alpha/romfs/bin/misc/plain.txt', 'from alpha')
    pc.put('alpha/romfs/bin/new/deep/er/file.bin', b'new' * 50)
    pc.put('alpha/romfs/bin/misc/second.txt', '')
    pc.put('alpha/romfs/desktop.ini', 'x')
    pc.put(f'alpha/romfs/{CONFIG}', speed)
    pc.put('beta/mod.toml', manifest('beta', name='Beta Mod'))
    pc.put('beta/romfs/bin/misc/plain.txt', 'from beta, longer than the game has it')
    pc.put('beta/assets/top.bin', 'assets')
    pc.put(f'beta/romfs/{CONFIG}', life)
    new_files = {'bin/new/deep/er/file.bin': b'new' * 50, 'bin/misc/second.txt': b''}
    files = pc.files('threads')
    differ(files, new_files | {'bin/misc/plain.txt': b'from beta, longer than the game has it', 'top.bin': b'assets', CONFIG: None})
    assert [r[1][0] for r in make.config_read(files[CONFIG])] == ['3.5', '2', '9']      # (both mods' values)
    pc.said('conflict in bin/misc/plain.txt, the whole file: Beta Mod wins over alpha', 'merged from alpha, Beta Mod', '[mods] on: alpha, beta',
            'alpha: 2 of the game\'s files, 0 inside packs, 2 new')
    # the same after a reboot, and without the pack index
    assert pc.files('image=first', 'reboot') == files
    # a changes file alone, and on top of a whole file
    pc.put(f'gamma/changes/{CONFIG}.toml', 'kJump = "7"\n')
    pc.put('gamma/romfs/bin/misc/other.dat', GAME['bin/misc/other.dat'])
    assert [r[1][0] for r in make.config_read(pc.files()[CONFIG])] == ['3.5', '7', '9']

    # inside packs: the pack's entry gives way (in every pack that has it) and the file is there loose
    pc = new(lib)
    pc.put('mods.toml', 'order = ["fs-one", "fs-two"]\n')
    pc.put('one/romfs/bin/things/t1.bin', 'one')
    pc.put('one/romfs/bin/things/t3.bin', 'three')
    pc.put('two/romfs/BIN/Things/t4.bin', 'four')
    for game in GAME | INDEX, GAME:
        (pc.dir / 'game.bin').write_bytes(romfs_make(game))
        files = pc.files('threads')
        assert make.pack_read(files[PACK], packed) == packed | dict.fromkeys(['bin/things/t1.bin', 'bin/things/t3.bin', 'bin/things/t4.bin'])
        assert make.pack_read(files[PACK2], common) == common | {'bin/things/t3.bin': None}
        assert files['bin/things/t1.bin'] == b'one' and files['bin/things/t3.bin'] == b'three' and files['bin/things/t4.bin'] == b'four'
        assert files.keys() - game.keys() == {'bin/things/t1.bin', 'bin/things/t3.bin', 'bin/things/t4.bin'}
        pc.said(f'{PACK}: 0 entries from mods, 0 new, 3 served as loose files', 'one: 0 of the game\'s files, 2 inside packs, 0 new')
    # with a whole pack of another mod, before and after
    whole = packed | {'bin/things/t1.bin': b'whole', 'bin/things/t5.bin': b'whole', 'bin/things/more.bin': b'more'}
    pc.put(f'pack/romfs/{PACK}', stored(whole))
    files = pc.files()
    assert make.pack_read(files[PACK], whole) == whole | dict.fromkeys(['bin/things/t1.bin', 'bin/things/t3.bin', 'bin/things/t4.bin']) | {'bin/things/t1.bin': b'whole'}
    # packed files: two mods' versions of one that is only in a pack are merged with the game's; and a mod's pack that was
    # packed again as a whole counts only with what it really changed
    pc = new(lib, GAME | {PACK: make.pack_make(packed, 5)})
    t5 = packed['bin/things/t5.bin']
    pc.put('mods.toml', 'order = ["fs-a", "fs-b"]\n')
    pc.put('a/romfs/bin/things/t5.bin', b'A' + t5[1:])
    pc.put('b/romfs/bin/things/t5.bin', t5[:-1] + b'B')
    files = pc.files()
    assert files['bin/things/t5.bin'] == b'A' + t5[1:-1] + b'B' and 'UNPACKED 1\n' in pc.out
    pc.said('bin/things/t5.bin: merged from a, b', '0 conflicts')
    many = {f'bin/things/n{i}.bin': bytes([i]) * 300 for i in range(20)}
    pc = new(lib, GAME | {PACK: make.pack_make(many, 5)})
    n1, n2 = {'bin/things/n1.bin': b'm' * 300}, {'bin/things/n2.bin': b'm' * 300}
    pc.put('mods.toml', 'order = ["fs-m", "fs-r"]\n')
    pc.put(f'm/romfs/{PACK}', make.pack_make(many | n1 | n2, 5))
    n2 = {'bin/things/n2.bin': b'r' * 300}
    pc.put(f'r/romfs/{PACK}', make.pack_make(many | n2, 9))
    assert make.pack_read(pc.files()[PACK], many) == many | n1 | n2
    assert 'UNPACKED 0' not in pc.out
    pc.said('1 conflicts')
    # Ceus's own layer wins over every mod
    pc = new(lib)
    pc.put(f'pack/romfs/{PACK}', stored(whole))
    seed = pc.dir / 'seed/romfs'
    pc.put('../seed/romfs/bin/things/t1.bin', 'seed')
    pc.put('../seed/romfs/top.bin', 'seed')
    pc.put('pack/romfs/top.bin', 'mod')
    files = pc.files(TEST_SEED=str(seed.parent))
    assert files['top.bin'] == files['bin/things/t1.bin'] == b'seed' and make.pack_read(files[PACK], whole)['bin/things/t1.bin'] is None
    # a mod whose folders are one level off is told so
    pc = new(lib)
    pc.put('off/romfs/data/nothing/top.bin', 'x')
    pc.run('image=image', 'rows')
    pc.said('off: 0 of the game\'s files, 0 inside packs, 1 new')
    # mods as files: a zip of what is in the folder, and one of the folder itself
    pc = new(lib)
    for file, top, data in ('mods/one.zip', '', 'one'), ('mods/two-1.0.0.pkmod', 'two/', 'two'):
        with zipfile.ZipFile(pc.dir / file, 'w', zipfile.ZIP_DEFLATED) as z:
            z.writestr(top + 'mod.toml', manifest(data))
            z.writestr(f'{top}romfs/bin/new/{data}.bin', data * 500)
            z.writestr(f'{top}changes/{CONFIG}.toml', f'{"kSpeed" if data == "one" else "kLife"} = "8"\n')
    files = pc.files()
    differ(files, {'bin/new/one.bin': b'one' * 500, 'bin/new/two.bin': b'two' * 500, CONFIG: None})
    assert [r[1][0] for r in make.config_read(files[CONFIG])] == ['8', '2', '8']
    # many mods (there were 15 at most)
    pc = new(lib)
    for i in range(40):
        pc.put(f'm{i:02}/romfs/bin/many/{i}.bin', str(i))
    differ(pc.files(), {f'bin/many/{i}.bin': str(i).encode() for i in range(40)})

    # legacy LayeredFS layouts: mixed-case RomFS/ExeFS, Atmosphere/Contents/<title>/RomFS, and double-nested wrapper folders
    pc = new(lib)
    pc.put('cap/RomFS/bin/misc/plain.txt', 'from cap')
    pc.put('cap/ExeFS/main.ips', 'unused')
    pc.put('atmo/Atmosphere/Contents/01001F5010DFA000/RomFS/bin/misc/other.dat', b'from atmo')
    pc.put('nested/Wrapper/01001F5010DFA000/RomFS/top.bin', 'from nested')
    pc.put('nested_atmo/Wrapper/Atmosphere/Contents/01001F5010DFA000/RomFS/bin/new/wrapped.bin', 'from nested atmo')
    files = pc.files('rows')
    differ(files, {
        'bin/misc/plain.txt': b'from cap',
        'bin/misc/other.dat': b'from atmo',
        'top.bin': b'from nested',
        'bin/new/wrapped.bin': b'from nested atmo',
    })
    assert 'exefs' in pc.rows['mods.on.fs-cap'][1].lower(), pc.rows['mods.on.fs-cap']


def test_order(new, lib):
    # Legacy ceus.ini mods_order (first wins) and mods_off are imported once into mods/mods.toml when mods.toml does
    # not exist yet; subsequent starts keep mods/mods.toml even when ceus.ini no longer has or changes those keys.
    pc = new(lib)
    for m in 'abc':
        pc.put(f'{m}/romfs/top.bin', m)
    top = lambda **env: pc.files(**env)['top.bin'].decode()
    assert top(TEST_ORDER='b|a|c', TEST_OFF='b') == 'a'
    pc.said('imported legacy mod order and switches from ceus.ini into mods/mods.toml', '[mods] on: c, a | off: b')
    assert 'disabled = ["fs-b"]' in pc.text('mods/mods.toml')
    # Next start after ceus.ini drops mods_order/mods_off: imported order and disabled list stay intact
    assert top() == 'a'
    assert 'imported legacy' not in pc.log
    # Next start with different legacy ceus.ini values: ignored because mods/mods.toml already exists
    assert top(TEST_ORDER='c|a|b', TEST_OFF='a') == 'a'
    # Re-enabling fs-b in the Mods tab updates mods/mods.toml and makes b win (imported at the end of order)
    pc.run('rows', 'set=mods.on.fs-b=1')
    assert pc.rows['mods.on.fs-b'][3] == '0' and top() == 'b'
    assert 'disabled = []' in pc.text('mods/mods.toml')
    # Legacy mods_off alone (empty mods_order) also imports once
    pc = new(lib)
    for m in 'ab':
        pc.put(f'{m}/romfs/top.bin', m)
    assert pc.files(TEST_OFF='a')['top.bin'].decode() == 'b'
    assert 'disabled = ["fs-a"]' in pc.text('mods/mods.toml')


def test_draw(new, lib):
    values = lambda b: [r[1][i] for r, i in zip(make.config_read(b)[1:4], (0, 0, 1))]
    others = lambda b: [make.config_read(b)[i] for i in (0, 4)] + [r[2:] for r in make.config_read(b)]
    levels = [['40', '60', '200'], ['100', '100', '500'], ['150', '150', '800']]
    pc = new(lib)
    for mods in range(4):
        if mods == 1:    # the game's file merged with a longer text: another layout
            pc.put('x/romfs/' + FCC, make.config_make([('kOther', ['something much longer than before', '1'], '0', '9')] + field[1:]))
            pc.put(f'y/changes/{FCC}.toml', 'kLast = "8"\n')
        elif mods == 2:  # a value of the mod's own stays the mod's
            pc.put(f'y/changes/{FCC}.toml', 'kArea00NpcLoadRadius = "75"\n')
            levels = [[a, '75', c] for a, _, c in levels]
        elif mods == 3:  # a file that can't be read as one
            shutil.rmtree(pc.dir / 'mods/y')
            pc.put('x/romfs/' + FCC, GAME[FCC][:200])
        for d, level in enumerate(levels):
            got = pc.files(TEST_DRAW=str(d))[FCC]
            if mods == 3:
                assert got == GAME[FCC][:200]
                continue
            assert values(got) == level, (mods, d, values(got))
            standard = got if not d else standard
            assert others(got) == others(standard) and len(got) == len(standard)
            pc.said(f"Ceus's setting has {3 - (mods == 2)} of 3 values, mods {int(mods == 2)}", f'[draw-distance] {["standard", "high", "ultra"][d]}, for {3 - (mods == 2)} of 3 values')


def test_author(new, lib, cc):
    # the names and values of the game's files, also without any mod
    pc = new(lib)
    assert pc.files(CEUS_MODS_SHOW=f'{CONFIG}|bin/misc/app_config/|top.bin|bin/nothing.dat') == GAME | INDEX
    pc.said('top.bin: no names to show', 'bin/nothing.dat: no names to show', 'the names of 3 files are in the mods folder, in .loader/names')
    text = pc.text(f'mods/.loader/names/{CONFIG}.toml')
    assert 'kSpeed' in text and (pc.dir / f'mods/.loader/names/{FCC}.toml').is_file()
    # ... which is a changes file
    pc.put(f'x/changes/{CONFIG}.toml', text.replace('5', '6'))
    got = make.config_read(pc.files()[CONFIG])
    assert [r[:2] for r in got][:2] == [(a, b) for a, b, *_ in player][:2] and got[2][1][0] == '6', (text, got)
    # a damaged mod.toml is an error of that mod, whatever is in it
    pc = new(lib)
    for name, extra in ('arrays', 'x = ' + '[' * 200000), ('tables', 'x = ' + '{a=' * 200000), ('names', '.'.join('a' * 200000) + ' = 1'):
        pc.put(name + '/mod.toml', manifest(name) + extra)
    pc.put('data/romfs/top.bin', 'data')
    differ(pc.files('rows'), {'top.bin': b'data'})
    pc.said('too many brackets inside each other', 'a name has too many parts')
    # the example mods
    pc = new(lib)
    examples = ROOT / 'modloader/examples'
    shutil.copytree(examples, pc.dir / 'mods', dirs_exist_ok=True)
    assert len(list(examples.iterdir())) == 2
    (pc.dir / 'mods/quiet-menus/bin/windows-x64').mkdir(parents=True), (pc.dir / 'mods/quiet-menus/bin/linux-x64').mkdir()
    cc('-O2', '-Wall', '-Wextra', '-Werror', *SO, '-Imodloader/core/include', '-o', pc.dir / 'mods/quiet-menus' / MOD_LIB, examples / 'quiet-menus/src/mod.c')
    pc.run('rows')
    assert pc.rows['mods.on.lucky_charm'][0] == 'Lucky Charm' and pc.rows['mods.allow.quiet_menus'][0] == 'Allow the code of Quiet Menus'
    assert pc.rows['mods.set.quiet_menus.quiet'][0] == 'Mute menu sounds'


SETTINGS = '''
[[settings]]
key = "add"
type = "number"
min = 0
max = 50
step = 0.5
default = 3
label = "Add"
description = "What is added."
[[settings]]
key = "kind"
type = "choice"
choices = ["one", "two words", "three"]
default = "two words"
label = "Kind"
restart = true
[[settings]]
key = "on"
type = "bool"
default = true
label = "On"
[[settings]]
key = "go"
type = "action"
label = "Go"
[[settings]]
key = "note"
type = "text"
default = "x"
label = "A text"
[[settings]]
key = "secret"
type = "bool"
default = false
label = "Hidden"
hidden = true
'''
HOOK = '[[hooks."1.1.1"]]\nname = "double"\ntarget = "main+{at}"\nword = {word}\nkind = "{kind}"\n'
hook = lambda kind, at='0x1000', word='0xaa0003e1': HOOK.format(kind=kind, at=at, word=word)


def test_code(new, lib, mods):
    pc = new(lib)
    pc.put('adds/mod.toml', manifest('adds', 'description = "Adds a number, as the test wants it, with a text that is far too long for the box."\n' + SETTINGS + hook('replace'), 'Adds'))
    pc.put('adds/' + MOD_LIB, mods[1].read_bytes())
    pc.put('adds/romfs/top.bin', 'adds')
    pc.put('data/romfs/bin/misc/plain.txt', 'data')
    # a mod with code waits until the player allows it, with all it brings; the others run
    pc.run('call=1000=5', 'rows')
    assert pc.calls() == [10] and 'HOOK' not in pc.out
    label, description, kind, value, default, enabled, restart, _ = pc.rows['mods.allow.adds']
    assert label == "Allow the code of Adds" and kind == '4' and enabled == '1' and pc.rows['mods.on.adds'][3] == '1'
    assert pc.rows['mods.on.adds'][1].endswith('...') and len(pc.rows['mods.on.adds'][1]) <= 67
    assert not any(k.startswith('mods.set') and pc.rows[k][2] == '0' for k in pc.rows)
    pc.said('[mods] on: data | off: adds')
    differ(pc.files(), {'bin/misc/plain.txt': b'data'})
    pc.run('press=mods.allow.adds')                                           # (pressed once: nothing yet)
    pc.run('press=mods.allow.adds', 'press=mods.allow.adds', 'call=1000=5', 'rows')
    assert pc.calls() == [10] and pc.rows['mods.allow.adds'][5] == '0'
    pc.said('the player allowed the code of adds')
    # allowed: from the next start on
    pc.run('call=1000=5', 'call=1100=5', 'rows', 'frame=20', 'saved', 'set=mods.set.adds.add=7.3', 'call=1000=5', 'set=mods.set.adds.kind=2', 'set=mods.set.adds.on=0',
           'press=mods.set.adds.go', 'reboot', 'saved', 'reboot', 'saved', 'call=1000=5', 'image=image', TEST_HLE_BYTES='128')
    assert pc.calls() == [13, 6, 17, 17] and pc.out.count('HOOK 1000') == 1, pc.out   # (7.3 is 7.5 in the slider's steps)
    assert 'mods.allow.adds' not in pc.rows
    assert [pc.rows['mods.set.adds.' + k][:1] + pc.rows['mods.set.adds.' + k][2:7] for k in ('add', 'kind', 'on', 'go')] == \
        [['Add', '3', '3', '3', '1', '0'], ['Kind', '2', '1', '1', '1', '1'], ['On', '1', '1', '1', '1', '0'], ['Go', '4', '0', '0', '1', '0']], pc.rows
    assert not {'mods.set.adds.note', 'mods.set.adds.secret'} & pc.rows.keys()
    pc.said('memory 0 0 -3 -3 -3 -3 -3', 'own memory 1 0 0 5', 'hle_bounds 0 90 -3 -3 -3 -3 -3 -3 -3',
            'saved_mem 0 1 0 1 -3 0', 'saved_mem 0 1 0 1 -3 -3',
            'game 1.1.1 on', 'changed add: 7.5', 'changed go', 'event FrameStart', 'event SaveWritten')
    assert pc.log.count('saved_mem 0 1 0 1 -3 -3') == 2, pc.log
    # broken config file path is shortened to config/bad_cfg.toml (no host path leak)
    (pc.dir / 'config/bad_cfg.toml').write_text('x = [\n', encoding='utf-8')
    pc.put('bad_cfg/mod.toml', manifest('bad_cfg', SETTINGS))
    pc.run('rows').said('config/bad_cfg.toml:', 'restore or repair config/bad_cfg.toml')
    assert str(pc.dir) not in pc.log
    shutil.rmtree(pc.dir / 'mods/bad_cfg')
    (pc.dir / 'config/bad_cfg.toml').unlink()
    assert romfs_read((pc.dir / 'image').read_bytes())['top.bin'] == b'adds'
    text = pc.text('config/adds.toml')
    assert re.search(r'^add = 7\.5', text, re.M) and 'kind = "three"' in text and 'on = false' in text, text
    pc.run('rows', 'call=1000=1')
    assert pc.rows['mods.set.adds.add'][3] == '7.5' and pc.rows['mods.set.adds.kind'][7] == 'three' and pc.calls() == [9]
    # changed code has to be allowed again
    (pc.dir / 'mods/adds' / MOD_LIB).write_bytes(mods[1].read_bytes() + b'\0')
    pc.run('call=1000=1', 'rows')
    assert pc.calls() == [2] and 'mods.allow.adds' in pc.rows
    pc.put('adds/' + MOD_LIB, mods[1].read_bytes())
    # two mods on one function: in load order, one hook in the game
    pc.put('0early/mod.toml', manifest('aearly', hook('take_over') + '[[dependencies]]\nid = "adds"\norder = "before"\n'))
    pc.put('0early/' + MOD_LIB, mods[2].read_bytes())
    pc.run('press=mods.allow.adds', 'press=mods.allow.adds', 'press=mods.allow.aearly', 'press=mods.allow.aearly')
    pc.run('call=1000=1', 'call=1000=2')
    assert pc.calls() == [209, 211] and pc.out.count('HOOK') == 1, pc.out
    pc.said('guest call 0, 41 -> 42, kept 1, nowhere -3')

    # places that can't be hooked: inside a function, another word there; the mod is off, the player sees why, the rest runs
    for at, word, why in ('0x1004', '0xd65f03c0', 'no game function starts there'), ('0x1000', '0x12345678', 'main'):
        pc = new(lib)
        pc.put('mid/mod.toml', manifest('mid', hook('take_over', at, word)))
        pc.put('mid/' + MOD_LIB, mods[2].read_bytes())
        pc.put('data/romfs/top.bin', 'data')
        pc.run('press=mods.allow.mid', 'press=mods.allow.mid')
        files = pc.files('call=1000=5', 'rows')
        assert pc.calls() == [10] and files['top.bin'] == b'data' and 'HOOK' not in pc.out
        pc.said(why, '[mods] on: data | off: mid')
        assert pc.rows['mods.on.mid'][1] != 'Version 1.0.0', pc.rows

    # a mod that ends the game while it starts is held at the next start, until it is allowed once more
    pc = new(lib)
    pc.put('bad/mod.toml', manifest('bad'))
    pc.put('bad/' + MOD_LIB, mods[3].read_bytes())
    pc.run('press=mods.allow.bad', 'press=mods.allow.bad')
    pc.run(code=9)
    pc.run('rows').said('the game stopped while its code was starting')
    assert 'mods.allow.bad' in pc.rows and 'mods.allow.bad' in pc.run('rows').rows
    pc.run('press=mods.allow.bad', 'press=mods.allow.bad')
    pc.run(code=9)


def main():
    with tempfile.TemporaryDirectory() as directory:
        d = Path(directory)
        core = ROOT / 'modloader/core'
        cc = lambda *args: subprocess.run([*CC, '-std=gnu11', '-g', '-fno-strict-aliasing', *map(str, args)], cwd=ROOT, check=True)
        libs = [] if WINDOWS else ['-lpthread', '-ldl', '-lm']
        lib = d / LIB
        cc('-O2', '-Wall', '-Wextra', '-fvisibility=hidden', *SO, '-D_FILE_OFFSET_BITS=64', f'-DCM_VERSION="{VERSION}"', f'-I{core}/include', f'-I{core}/src', '-Imodloader/src',
           *sorted((core / 'src').glob('*.c')), *sorted((ROOT / 'modloader/src').glob('*.c')), '-o', lib, *libs)
        (d / 'odd.c').write_text('#include "modloader/src/cm_api.h"\n' + ('__declspec(dllexport) ' if WINDOWS else '') + 'const CmLoaderApi *ceus_modloader(uint32_t v) { (void)v; return 0; }\n')
        odd = d / 'odd.bin'
        cc(*SO, '-I.', d / 'odd.c', '-o', odd)
        mods = {}
        for i in 1, 2, 3:
            mods[i] = d / f'mod{i}.bin'
            cc('-O1', '-Wall', *SO, f'-DMOD={i}', f'-I{core}/include', '-Wno-unused-function', 'tools/test_modloader_mod.c', '-o', mods[i])
        exe = d / ('host.exe' if WINDOWS else 'host')
        cc('-O1', '-Wall', '-Wno-unused-function', '-Wno-format', '-D_FILE_OFFSET_BITS=64', *(['-DWIN32_LEAN_AND_MEAN'] if WINDOWS else []), '-Iruntime', 'tools/test_modloader_host.c',
           'runtime/modloader_host.c', 'runtime/settings_api.c', '-o', exe, *(libs or ['-lpthread']))
        for header in 'modloader/src/cm_api.h', 'runtime/modloader_host.h':
            subprocess.run([*CC, '-std=c++17', '-Wall', '-fsyntax-only', '-x', 'c++', header], cwd=ROOT, check=True, stderr=subprocess.DEVNULL)
        count = iter(range(1000))
        new = lambda lib_, game=None: Pc(d / f'pc{next(count)}', exe, lib_, game)
        assert romfs_read(romfs_make(GAME | INDEX)) == GAME | INDEX
        for part in lambda: test_library(new, lib, odd), lambda: test_files(new, lib), lambda: test_order(new, lib), lambda: test_draw(new, lib), lambda: test_author(new, lib, cc), lambda: test_code(new, lib, mods):
            part()
    print('PASS: mod loader (library choice, game files, order, draw distance, settings, code mods)')


if __name__ == '__main__':
    main()
