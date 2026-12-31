"""Run real console checks. Use a disposable field fixture, never a player's save."""
import argparse
import ctypes
import json
import os
from pathlib import Path
import re
import shutil
import socket
import subprocess
import tempfile
import threading
import time


def check_memory(full):
    if os.name == 'nt':
        status = ctypes.create_string_buffer(64)
        ctypes.c_uint32.from_buffer(status).value = 64
        if not ctypes.windll.kernel32.GlobalMemoryStatusEx(status):
            raise OSError('Cannot check available memory')
        available = ctypes.c_uint64.from_buffer(status, 16).value
        commit = ctypes.c_uint64.from_buffer(status, 32).value
        if commit < 4 << 30:
            raise RuntimeError('Need 4 GiB free commit')
    else:
        available = os.sysconf('SC_AVPHYS_PAGES') * os.sysconf('SC_PAGE_SIZE')
    if available < ((8 if full else 2) << 30):
        raise RuntimeError('Insufficient free memory for this run')


def attach_job(p):
    import ctypes
    from ctypes import wintypes
    k = ctypes.WinDLL('kernel32', use_last_error=True)
    k.CreateJobObjectW.restype = wintypes.HANDLE
    job = wintypes.HANDLE(k.CreateJobObjectW(None, None))
    limits = ctypes.create_string_buffer(144)  # JOBOBJECT_EXTENDED_LIMIT_INFORMATION, x64
    ctypes.c_uint32.from_buffer(limits, 16).value = 0x2000  # KILL_ON_JOB_CLOSE
    if not (job and k.SetInformationJobObject(job, 9, limits, len(limits)) and
            k.AssignProcessToJobObject(job, wintypes.HANDLE(int(p._handle)))):
        p.kill()
        p.wait()
        raise ctypes.WinError(ctypes.get_last_error())
    return job


def code_checks(run):
    assert run('state')['phase'] == 'code'
    assert run('script.list')['count'] > 0 and run('script.check 1')['loaded']
    assert run('data.species 25')['present'] == run('lua return PersonalSystem.CheckPokeExist(25,0)')
    assert run('lua return 3+4') == 7
    assert run('lua return string.char(255)') == '\ufffd'
    run('lua return (', fail=True)
    assert run('lua return true') is True
    assert run('call 2b8dc80 85')['w0'] == run('data.move 85')['type']
    run('mem.read 0', fail=True)
    run('mem.write 0 00', fail=True)
    # Temporarily change one zero byte in the absent game manager slot.
    address = '70042a7000'
    assert run('mem.read ' + address + ' 1') == '00'
    run('watch ' + address + ' 1')
    try:
        run('mem.write ' + address + ' 01')
        assert run('watch ' + address + ' 1') == dict(hex='01', changed=True)
        assert run('mem.read ' + address + ' 1') == '01'
    finally:
        run('lab.reset')
    assert run('mem.read ' + address + ' 1') == '00'
    run('player.pos', fail=True)


def data_checks(run):
    assert run('data.move 33')['power'] == 40
    assert run('data.item 1710')['pocket'] == 0
    assert run('data.shop 1')['items'][0]['item'] == 1710
    assert run('data.drop 2')['items'][0]['weight'] == 40
    assert run('evolution.check 25')['evolutions'][0]['target'] == 26
    for bank, idx in [('item', 1710), ('move', 33), ('species', 25), ('ability', 1), ('nature', 1), ('type', 1)]:
        assert run(f'text.get {bank} {idx}')['text']
    assert run('data.species 25')['hp'] == 35
    assert run('calc.stats 25 50')['hp'] == 122
    assert run('calc.stats 25 50 10')['hp'] == 181
    assert run('calc.exp 100 50 50')['exp'] == 1001
    assert run('calc.damage 80 50 100 100')['damage'] == 101
    assert run('calc.damage 80 50 100 100 1 0')['damage'] == 151
    assert run('calc.catch 25 10 10 30')['chance'] < run('calc.catch 25 10 1 30 30 5 6')['chance']
    made = run('pokemon.make 25 50 1')
    assert made['exp'] == 125000 and made['pid'] != run('pokemon.make 25 50 123')['pid']
    run('calc.catch 25 10 31 30', fail=True)
    run('data.item 0', fail=True)


def wait_field(run, deadline, area=None):
    while time.monotonic() < deadline:
        state = run('state')
        if state['phase'] == 'field' and (not area or state['area'] == area):
            time.sleep(2)
            return
        time.sleep(.25)
    raise TimeoutError('Did not reach requested field')


def world_checks(run, full):
    pos = run('player.pos')
    x, y, z = (pos[k] for k in 'xyz')
    run('player.warp nan 0 0', fail=True)
    run(f'player.warp {x+.5} {y} {z}')
    if full:
        time.sleep(.5)
    assert abs(run('player.pos')['x'] - x - .5) < .1
    run(f'player.warp {x} {y} {z}')
    before = run('money.get')['money']
    run('money.give 2')
    assert run('money.get')['money'] == before + 2

    def count():
        return sum(row['count'] for row in run('bag.list') if row['item'] == 1710)

    before = count()
    run('bag.give 1710 2')
    assert count() == before + 2
    run('time.set 12 30')
    assert run('time.get')['hour'] == 12
    run('weather.set 2')
    assert run('weather.get')['weather'] == 2
    run('weather.set 0')
    assert run('weather.get')['override'] == 0
    assert isinstance(run('box.list 1'), list)
    assert run('dex.get 25')['caught'] >= 0
    return pos


def party_checks(run):
    before = run('party.list')
    run('party.add 25 30')
    party = run('party.list')
    assert len(party) == len(before) + 1
    assert party[-1]['species'] == 25 and party[-1]['level'] == 30
    assert party[-1]['hp'] == party[-1]['max_hp'] > 0


def exercise(p, log, tmp, mode):
    deadline = time.monotonic() + 180
    while time.monotonic() < deadline:
        if p.poll() is not None:
            raise RuntimeError(f'Game exited early ({p.returncode})')
        match = re.search(rb'\[bridge\] listening on 127\.0\.0\.1:(\d+)', log.read_bytes())
        if match:
            break
        time.sleep(.1)
    else:
        raise TimeoutError('Bridge did not start')
    with socket.create_connection(('127.0.0.1', int(match[1])), 30) as sock, sock.makefile('rb') as reader:
        expected = 0

        def run(line, fail=False):
            nonlocal expected
            expected += 1
            sock.sendall(json.dumps(dict(id=expected, cmd=line)).encode() + b'\n')
            reply = json.loads(reader.readline())
            assert reply['id'] == expected and reply['ok'] != fail, (line, reply.get('error'))
            return reply.get('result')

        assert run('ping') == 'pong'
        assert run('help calc.exp')[0]['name'] == 'calc.exp'
        assert isinstance(run('log.tail 2'), str)
        assert run('batch ["ping","calc.exp 100 50 50"]')[1]['result']['exp'] == 1001
        if mode == 'code':
            code_checks(run)
        elif mode == 'full':
            wait_field(run, deadline)
        else:
            assert run('state')['phase'] == 'frozen'
        data_checks(run)
        if mode != 'code':
            pos = world_checks(run, mode == 'full')
            areas = {a['index']: a['area'] for a in run('area.list')}
            if mode == 'full':
                for kind, name in [('work', 'WSYS_ADDITIONAL_BAG_SLOT_NUM'), ('flag', 'FSYS_AREA_01_OPEN')]:
                    before = run(f'{kind}.get {name}')['value']
                    value = int(not before)
                    run(f'{kind}.set {name} {value}')
                    assert run(f'{kind}.get {name}')['value'] == value
                    run(f'{kind}.set {name} {before}')
                run('pad.press X')
                run('pad.hold ZL 15')
                run('pad.stick R .5 0 12')
                time.sleep(.2)
                run('pad.clear')
                run('pad.stick L 0 1 40')
                time.sleep(2)
                assert abs(run('player.pos')['x'] - pos['x']) > .2
                recorded = (tmp / 'inputs').read_text()
                assert all(':' + key + ':' in recorded for key in ('X', 'ZL', 'rs', 'ls'))
                run('pad.press UP')
                time.sleep(1.3)
                assert run('state')['phase'] != 'field'
                run('pad.press B')
                wait_field(run, deadline)
                run(f"player.warp {pos['x']} {pos['y']} {pos['z']}")
                time.sleep(.6)
                run('area.go 0', fail=True)
                answers = run('batch ["area.go 34","area.go 34"]')
                assert answers[0]['ok'] and not answers[1]['ok']
                wait_field(run, deadline, areas[34])
                # The set can be empty at a landing point. Wait for streaming
                # and validate every observed record without assuming a seed.
                for _ in range(16):
                    nearby = run('pokemon.near')
                    if nearby:
                        break
                    time.sleep(.5)
                assert isinstance(nearby, list)
                assert all(1 <= row['species'] <= 905 and 1 <= row['level'] <= 100 for row in nearby)
                print(f"area 34 at {run('player.pos')}, {len(nearby)} nearby records")
            party_checks(run)
            if mode == 'frozen':
                run('lab.reset')
                assert run('player.pos') == pos
        run('quit')
        assert p.wait(timeout=10) == 0
        print(f'{mode} passed ({expected} requests)')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('exe', type=Path)
    parser.add_argument('extracted', type=Path)
    group = parser.add_mutually_exclusive_group()
    group.add_argument('--field', type=Path, help='Also run hidden play on a copy of this early field fixture')
    group.add_argument('--frozen', type=Path, help='Use this snapshot with its matching executable')
    args = parser.parse_args()
    exe, extracted = args.exe.resolve(strict=True), args.extracted.resolve(strict=True)
    for mode in (['frozen'] if args.frozen else ['code', 'full'] if args.field else ['code']):
        check_memory(mode == 'full')
        with tempfile.TemporaryDirectory() as folder:
            tmp = Path(folder)
            for d in ('mods', 'build'):
                (tmp / d).mkdir()
            if mode == 'full':
                shutil.copytree(args.field, tmp / 'save')
            else:
                (tmp / 'save').mkdir()
            (tmp / 'ceus.ini').write_text('fullscreen = 0\ndiscord_presence = 0\nfps60 = 0\nvolume = 0\n')
            env = {k: v for k, v in os.environ.items() if not k.startswith('CEUS_') and k != 'DITTOBYTE_LAUNCHER'}
            env.update(CEUS_DEV='1', CEUS_BRIDGE_PORT='0', CEUS_NO_AUDIO='1', CEUS_HIDDEN='1', CEUS_NO_USER_INPUT='1',
                       CEUS_DATA=folder, CEUS_MODS_DIR=str(tmp/'mods'), CEUS_SAVE_DIR=str(tmp/'save'),
                       CEUS_SETTINGS=str(tmp/'ceus.ini'), CEUS_KBD_AUTO='Test', CEUS_FPS='30', CEUS_SMOOTH60='0',
                       CEUS_WINDOW='1280x720', CEUS_SCREENSHOT_DIR=folder)
            option = '--lab=code'
            if mode == 'full':
                option = '--play'
                env.update(CEUS_INPUT=','.join(f'{i}:A:3' for i in range(240, 360, 35)), CEUS_RECORD_INPUT=str(tmp/'inputs'))
            if mode == 'frozen':
                option = '--lab=frozen:' + str(args.frozen.resolve(strict=True))
            log = tmp / 'game.log'
            with log.open('wb') as f:
                p = subprocess.Popen([exe, extracted, option], cwd=exe.parent, env=env, stdout=f, stderr=f,
                                     creationflags=getattr(subprocess, 'CREATE_NO_WINDOW', 0))
            job = attach_job(p) if os.name == 'nt' else None
            timer = threading.Timer(210, p.kill)
            timer.daemon = True
            timer.start()
            try:
                exercise(p, log, tmp, mode)
            finally:
                timer.cancel()
                if p.poll() is None:
                    p.kill()
                    p.wait()
                if job:
                    ctypes.windll.kernel32.CloseHandle(job)


if __name__ == '__main__':
    main()
