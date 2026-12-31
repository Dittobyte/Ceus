#!/usr/bin/env python3
"""The lab (runtime/lab.c, docs/testing/lab.md): starts it, calls the game's own functions, makes calls go wrong on purpose,
checks that memory comes back, and quits. No window, no sound, nothing of the player's is written.

    python tools/test_lab.py --ceus build/Ceus.exe --data FOLDER [--frozen FILE] [--full --save FOLDER]

FOLDER holds extracted/ (CEUS_DATA by default). FILE is a world written by lab.freeze; without it that part is left out.
--full also runs the whole game twice, one after the other (about 1.5 GB of memory), on a copy of the save in --save.
"""
import argparse
import json
import os
import re
import shutil
import socket
import struct
import subprocess
import sys
import tempfile
import time

MAIN = 0x7000000000
BASE_DAMAGE, PERSONAL, PERSONAL_TABLE = '83dde0', '2b53064', 0x42f23a0
CALLS_ITSELF, SLOT = '11ebc4', 0x88  # calls the method at SLOT of the object it is given
NEW_RANDOM = 'cb8524'  # a fresh random number, as every generator of the game gets its first one
SAVE_SYSTEM, MISC, MONEY_GET, MONEY_ADD = 0x42a6ee0, 0x260, '10171a4', '10171c8'

# (no console window, and other programs go first)
QUIET = getattr(subprocess, 'CREATE_NO_WINDOW', 0) | getattr(subprocess, 'BELOW_NORMAL_PRIORITY_CLASS', 0)


class Lab:
    def __init__(self, exe, data, option, folder, **more):
        for name in ('save', 'mods'):
            os.makedirs(os.path.join(folder, name), exist_ok=True)
        env = dict(os.environ, CEUS_DATA=data, CEUS_SETTINGS=os.path.join(folder, 'ceus.ini'),
                   CEUS_SAVE_DIR=os.path.join(folder, 'save'), CEUS_MODS_DIR=os.path.join(folder, 'mods'),
                   CEUS_NO_AUDIO='1', CEUS_HIDDEN='1', CEUS_NO_USER_INPUT='1', CEUS_BRIDGE_PORT='0', **more)
        fd, self.path = tempfile.mkstemp('.log', dir=folder)
        self.log = os.fdopen(fd, 'wb')
        self.start = time.time()
        self.p = subprocess.Popen([exe, os.path.join(data, 'extracted'), option], env=env, stdin=subprocess.DEVNULL,
                                  stdout=self.log, stderr=self.log, creationflags=QUIET)
        self.sock = None
        try:
            port = None
            while not port:
                m = re.search(r'\[bridge\] listening on 127\.0\.0\.1:(\d+)', self.text())
                port = int(m[1]) if m else None
                if not port and (self.p.poll() is not None or time.time() - self.start > 30):
                    raise RuntimeError('the lab did not start (exit %s):\n%s' % (self.p.poll(), self.text()[-1500:]))
                time.sleep(0.01)
            self.sock = socket.create_connection(('127.0.0.1', port), 10)
            self.file = self.sock.makefile('rb')
            self.n = 0
            self.need('lab.info' if option == '--lab' else 'lab.limit 5000')  # (answered once the lab takes commands)
            self.seconds = time.time() - self.start
        except BaseException:
            self.stop()
            raise

    def text(self):
        with open(self.path, 'rb') as f:
            return f.read().decode('utf-8', 'replace')

    def cmd(self, line, timeout=30):
        self.n += 1
        self.sock.settimeout(timeout)
        self.sock.sendall((json.dumps({'id': self.n, 'cmd': line}) + '\n').encode())
        answer = self.file.readline()
        if not answer:
            raise RuntimeError('the lab ended during %r:\n%s' % (line, self.text()[-1500:]))
        answer = json.loads(answer)
        return answer['ok'], answer.get('result', answer.get('error'))

    def need(self, line):
        ok, r = self.cmd(line)
        assert ok, '%s: %s' % (line, r)
        return r

    def error(self, line, words):
        ok, r = self.cmd(line)
        assert not ok and words in r, '%s: expected an error with %r, got %r' % (line, words, r)

    def quad(self, address):
        r = self.need('lab.call sym:memcpy z:8 0x%x 8' % address)
        return struct.unpack('<Q', bytes.fromhex(r['buffers'][0]))[0]

    def stop(self):
        if self.p.poll() is None:
            try:
                self.cmd('quit', 5)
                self.p.wait(5)
            except Exception:
                self.p.kill()
                self.p.wait()
        if self.sock:
            self.sock.close()
        self.log.close()


def damage(power, level, attack, defence):
    return 'lab.call %s b:%s' % (BASE_DAMAGE, struct.pack('<6i', power, level, attack, defence, 0, 0).hex())


def code_level(lab):
    info = lab.need('lab.info')
    assert info['ready'] and info['level'] == 'code' and info['broken'] is None, info
    print('  start %.1f s, %d MB' % (lab.seconds, info['private_mb']))

    # the game's own function, on settings the game's own loader read (without them it answers -1)
    first = lab.need(damage(80, 50, 100, 100))
    assert first['w0'] == 101, first
    row = lab.need('lab.call %s 25 0' % PERSONAL)['x0']
    assert int(row, 16) > MAIN, row
    print('  calls: base damage and the species table answer')

    # each way a call can go wrong ends as an error for that call, and the lab goes on
    lab.need('lab.limit 300')
    at = int(lab.need('lab.call sym:memcpy z:8 0x%x 8' % MAIN)['x0'], 16)  # where the first buffer of a call is
    itself = struct.pack('<Q', at).ljust(SLOT, b'\0') + struct.pack('<Q', MAIN + int(CALLS_ITSELF, 16))
    for line, words in (
            ('lab.call %s b:%s' % (CALLS_ITSELF, itself.hex()), 'Crash'),
            ('lab.call sym:memset 0x7300000000 1 16', 'Crash: writing address 0x7300000000'),  # reserved, not the game's
            ('lab.call sym:memcpy z:8 0x7300000000 8', 'Crash: reading address 0x7300000000'),
            ('lab.call sym:memset 0x10 1 16', 'Crash: writing address 0x10'),
            ('lab.call sym:memset 0x%x 1 16' % (MAIN + 0x1000), 'Crash: writing address'),      # code
            ('lab.call sym:abort', 'The game stopped'),
            ('lab.call sym:_ZN2nn2os11SleepThreadENS_8TimeSpanE 100000000000', 'Took too long'),
            ('lab.call sym:_ZN2nn2os9WaitEventEPNS0_9EventTypeE z:64', 'Took too long'),
            ('lab.bench 100000000 %s 25 0' % PERSONAL, 'Took too long'),
            ('lab.call 83dde1', 'No game function starts there')):
        t = time.time()
        lab.error(line, words)
        assert time.time() - t < 3, '%s took %.1f s' % (line, time.time() - t)
        again = lab.need(damage(80, 50, 100, 100))
        assert again == first, 'after %r: %r' % (line, again)
    lab.need('lab.limit 5000')
    print('  errors: crash, wild pointer, write to code, endless recursion, abort, endless wait and endless loop end only their call')

    # memory comes back: a wiped table row breaks the lookup, lab.reset repairs it
    lab.need('lab.call sym:memset 0x%x 0 32' % (MAIN + PERSONAL_TABLE + 25 * 32))
    ok, r = lab.cmd('lab.call %s 25 0' % PERSONAL)
    assert not ok or r['x0'] != row, 'the table row was wiped and the lookup still answers %r' % r
    lab.need('lab.call sym:memset 0x%x 0 32' % (MAIN + PERSONAL_TABLE + 26 * 32))
    assert lab.need('lab.reset')['pages'] > 0
    assert lab.need('lab.call %s 25 0' % PERSONAL)['x0'] == row
    lab.need('lab.call %s 26 0' % PERSONAL)
    print('  reset: changed memory comes back')

    r = lab.need('lab.bench 200000 ' + damage(80, 50, 100, 100).split(' ', 1)[1])
    assert r['different'] == 0 and r['per_second'] > 10000, r
    print('  speed: %.1f million base damage calls per second' % (r['per_second'] / 1e6))


def frozen_level(lab):
    info = lab.need('lab.info')
    assert info['ready'] and info['level'] == 'frozen', info
    print('  start %.1f s, %d MB' % (lab.seconds, info['private_mb']))
    misc = lab.quad(lab.quad(MAIN + SAVE_SYSTEM) + MISC)
    get = lambda: lab.need('lab.call %s 0x%x' % (MONEY_GET, misc))['w0']
    before = get()
    lab.need('lab.call %s 0x%x 100' % (MONEY_ADD, misc))
    assert get() == before + 100, get()
    pages = lab.need('lab.reset')['pages']
    assert pages > 0 and get() == before, (pages, get())
    # a crash also puts back what the call before it changed
    lab.need('lab.call %s 0x%x 100' % (MONEY_ADD, misc))
    lab.error('lab.call sym:memset 0x10 1 16', 'Crash')
    assert get() == before
    print('  world: money changes and comes back')


def other_build(exe, data, frozen, folder):
    """A file from another build of Ceus is refused before anything of it is used (here: its first page, marked as such)."""
    with open(frozen, 'rb') as f:
        page = bytearray(f.read(0x10000))
    page[16:24] = struct.pack('<Q', len(page))  # the file's size
    page[24] ^= 1                               # the build that wrote it
    path = os.path.join(folder, 'other.bin')
    with open(path, 'wb') as f:
        f.write(page)
    p = subprocess.run([exe, os.path.join(data, 'extracted'), '--lab=frozen:' + path], env=dict(os.environ, CEUS_DATA=data),
                       capture_output=True, text=True, timeout=20, creationflags=getattr(subprocess, 'CREATE_NO_WINDOW', 0))
    assert p.returncode == 3 and 'made by another build of Ceus' in p.stderr, (p.returncode, p.stderr[-500:])
    print("  another build's file is refused")


def full_level(exe, data, folder, save, seed):
    """One run of the whole game, tick by tick. Returns what it looked like on the way: the next run must be the same."""
    shutil.rmtree(os.path.join(folder, 'save'), ignore_errors=True)
    shutil.copytree(save, os.path.join(folder, 'save'))
    presses = ','.join('%d:A:6' % f for f in range(300, 1300, 35))  # (past the title and the "Continue")
    lab = Lab(exe, data, '--lab', folder, CEUS_DEV='1', CEUS_LAB_PAUSED='1', CEUS_LAB_SEED=str(seed), CEUS_INPUT=presses)
    seen = []
    try:
        def look():
            i = lab.need('lab.info')
            assert i['level'] == 'full' and i['slips'] == 0 and not i['stuck'], i
            seen.append([i[k] for k in ('ticks', 'game_ms', 'presents', 'turns', 'gpu_lists', 'randoms')] +
                        [lab.cmd(c) for c in ('state', 'player.pos', 'time.get', 'weather.get', 'money.get', 'bag.list', 'party.list')])
            return i
        lab.need('lab.pause')
        assert look()['ticks'] == 0
        t = time.time()
        ok, r = lab.cmd('lab.step 600', 120)
        assert ok and r['stepped'] == 600, r
        a = look()
        assert a['ticks'] == 600, a
        assert lab.need('state')['phase'] == 'field', lab.need('state')
        lab.need('pad.stick L 0.0 1.0 60')
        for n in (1, 7, 92):
            assert lab.need('lab.step %d' % n)['stepped'] == n
            b = look()
            assert b['ticks'] - a['ticks'] == n and b['presents'] - a['presents'] == n, (a, b)
            assert abs(b['game_ms'] - a['game_ms'] - n * 1000 / 30) <= 1.5, (a, b)  # each tick is 1/30 second
            a = b
        assert seen[-1][7] != seen[1][7], 'the player did not walk: %r' % (seen[-1][7],)
        print('  700 ticks in %.1f s, %d MB' % (time.time() - t, a['private_mb']))

        random = lambda: lab.need('lab.call ' + NEW_RANDOM)['x0']
        seen.append(random())
        drawn = []
        for n in (5, 6, 5):
            lab.need('lab.seed %d' % n)
            drawn.append((random(), random()))
        assert drawn[0] == drawn[2] != drawn[1] and drawn[0][0] != drawn[0][1], drawn

        time.sleep(0.3)
        assert lab.need('lab.info')['ticks'] == a['ticks'], 'the game went on while paused'
        lab.error('lab.step 0', 'Use lab.step')
        lab.need('lab.speed 1')
        lab.need('lab.run')
        lab.error('lab.step 1', 'Use lab.pause first')
        time.sleep(1.5)
        n = lab.need('lab.pause')['ticks'] - a['ticks']
        assert 35 <= n <= 50, '%d ticks in 1.5 seconds at normal speed' % n
        lab.need('lab.speed 0')
        assert lab.need('lab.step 60')['per_second'] > 40
    finally:
        lab.stop()
    assert lab.p.returncode == 0, 'exit code %s' % lab.p.returncode
    return seen


def full_twice(exe, data, folder, save):
    print('level full')
    one, two = (full_level(exe, data, folder, save, 1) for _ in range(2))
    for a, b in zip(one, two):
        assert a == b, 'two equal runs differ:\n%r\n%r' % (a, b)
    print('  two equal runs are equal: %d thread turns, %d command lists' % (one[-2][3], one[-2][4]))


def main():
    a = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    a.add_argument('--ceus', required=True)
    a.add_argument('--data', default=os.environ.get('CEUS_DATA'))
    a.add_argument('--frozen')
    a.add_argument('--full', action='store_true')
    a.add_argument('--save')
    a = a.parse_args()
    if sys.platform != 'win32':
        print('skipped: the lab is there on Windows only')
        return
    if not a.data or not os.path.isdir(os.path.join(a.data, 'extracted')):
        sys.exit('--data: a folder with extracted/ in it')
    if a.full and not (a.save and os.path.isdir(a.save)):
        sys.exit('--full: --save needs the folder of a save that stands in the field')
    exe, data = os.path.abspath(a.ceus), os.path.abspath(a.data)
    with tempfile.TemporaryDirectory(prefix='ceus-lab-') as folder:
        jobs = [('code', '--lab=code', code_level)]
        if a.frozen:
            jobs += [('frozen', '--lab=frozen:' + os.path.abspath(a.frozen), frozen_level)]
        for name, option, check in jobs:
            print('level', name)
            lab = Lab(exe, data, option, folder)
            try:
                check(lab)
            finally:
                lab.stop()
            assert lab.p.returncode == 0, 'exit code %s' % lab.p.returncode
        if a.frozen:
            other_build(exe, data, a.frozen, folder)
        if a.full:
            full_twice(exe, data, folder, os.path.abspath(a.save))
        print('several at once')
        labs = []
        try:
            started = []
            for _ in range(3):  # (started together, as a bulk run does)
                started.append(subprocess_lab(exe, data, jobs[-1][1], folder))
            labs = [s() for s in started]
            for lab in labs:
                assert lab.need('lab.info')['ready']
        finally:
            for lab in labs:
                lab.stop()
    print('lab: all checks passed')


def subprocess_lab(exe, data, option, folder):
    """Starts a lab on a thread; the returned function waits for it."""
    import threading
    box = {}

    def go():
        try:
            box['lab'] = Lab(exe, data, option, folder)
        except BaseException as e:
            box['error'] = e
    t = threading.Thread(target=go)
    t.start()

    def wait():
        t.join()
        if 'error' in box:
            raise box['error']
        return box['lab']
    return wait


if __name__ == '__main__':
    main()
