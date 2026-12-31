"""Compile the real queue and bridge with a fake command. No game files required."""
import json
import os
from pathlib import Path
import re
import shlex
import socket
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]

HARNESS = r'''
#include "console.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
#define pause_tick() Sleep(1)
#else
#include <unistd.h>
#define pause_tick() usleep(1000)
#endif
extern void console_pad_input(uint64_t *, int32_t *, int32_t *, int32_t *, int32_t *);
static bool sample(ConsoleCall *c, char *out, size_t cap) {
    (void)c;
    uint64_t b = 2; /* B from CEUS_INPUT */
    int32_t lx = 0, ly = 0, rx = 0, ry = 0;
    console_pad_input(&b, &lx, &ly, &rx, &ry);
    snprintf(out, cap, "[%u,%d,%d,%d,%d]", (unsigned)b, lx, ly, rx, ry);
    return true;
}
static int replies;
static bool echo(ConsoleCall *c, char *out, size_t cap) {
    assert(c->cpu == (Cpu *)1);
    if (c->argc != 2) { strcpy(out, "need \"one\"\nargument"); return false; }
    return console_quote(out, cap, c->argv[1]);
}
static bool big(ConsoleCall *c, char *out, size_t cap) {
    (void)c;
    memset(out, 'x', cap-3);
    out[0] = out[cap-4] = '"';
    out[cap-3] = 0;
    return true;
}
static void done(void *user, bool ok, const char *s) {
    assert(user && ok == (*(int *)user != 0));
    if (ok) assert(!strcmp(s, "\"x\""));
    replies++;
}
int main(int argc, char **argv) {
    console_set_level(atoi(argv[1]));
    console_register("echo", "TEXT", "Say \"hello\".", CONSOLE_GAME_THREAD, echo);
    console_register("world", "", "", CONSOLE_GAME_THREAD | CONSOLE_NEEDS_WORLD, echo);
    console_register("full", "", "", CONSOLE_GAME_THREAD | CONSOLE_NEEDS_TICKS, echo);
    console_register("sample", "", "", CONSOLE_GAME_THREAD, sample);
    console_register("lab.step", "N", "", CONSOLE_ANY_THREAD, echo);
    console_register("big", "", "", CONSOLE_GAME_THREAD, big);
    int yes = 1, no = 0;
    for (int i = 0; i < 64; i++) assert(console_submit("echo x", done, &yes));
    assert(!replies && !console_submit("echo x", done, &no));
    console_drain((Cpu *)1);
    assert(replies == 65 && !console_ticks());
    console_tick((Cpu *)1);
    assert(console_ticks() == (atoi(argv[1]) == 3));
    console_boot();
    console_boot();
    if (argc > 2) {
        for (unsigned i = 0; console_command(i); i++) assert(strncmp(console_command(i)->name, "pad.", 4));
        char out[64];
        assert(sample(NULL, out, sizeof out) && !strcmp(out, "[2,0,0,0,0]"));
        return 0;
    }
    for (;;) { console_tick((Cpu *)1); pause_tick(); }
}
'''


def connect(port):
    s = socket.create_connection(('127.0.0.1', port), timeout=6)
    return s, s.makefile('rb')


def ask(sock, reader, cmd, ident=1):
    sock.sendall(json.dumps(dict(id=ident, cmd=cmd)).encode() + b'\n')
    r = json.loads(reader.readline())
    assert r['id'] == ident and isinstance(r['tick'], int), r
    assert set(r) == {'id', 'tick', 'ok', 'result' if r['ok'] else 'error'}, r
    return r


def check(exe, level):
    p = subprocess.Popen([exe, str(level)], env=dict(os.environ, CEUS_BRIDGE_PORT='0'),
                         stderr=subprocess.PIPE)
    try:
        line = p.stderr.readline()
        m = re.fullmatch(rb'\[bridge\] listening on 127\.0\.0\.1:(\d+)\r?\n', line)
        assert m, line
        port = int(m[1])
        s, r = connect(port)
        t, u = connect(port)
        with s, r, t, u:
            assert ask(s, r, 'ping')['result'] == 'pong'
            assert ask(s, r, 'state')['result']['phase'] == ('code', 'frozen', 'unknown')[level-1]
            assert ask(t, u, 'help echo')['result'][0]['help'] == 'Say "hello".'
            assert ask(s, r, 'world ok')['ok'] == (level >= 2)
            assert ask(s, r, 'full ok')['ok'] == (level == 3)
            assert ask(s, r, ' \t echo  λ😀 ')['result'] == 'λ😀'
            for bad in ('', '  ', 'missing', 'echo', 'echo a b', 'ping a', 'echo ' + 'x'*4091,
                        'echo ' + 'x '*64, 'batch ["ping",]', 'batch ["ping",42]', 'batch ['):
                assert not ask(s, r, bad)['ok'], bad[:80]
            s.sendall(b'{"cmd":"pi')
            assert ask(t, u, 'ping')['ok']
            s.sendall(b'ng","id":-4}\r\n{"id":5,"cmd":"ping"}\n')
            assert [json.loads(r.readline())['id'] for _ in range(2)] == [-4, 5]
            for data in (b'null', b'{}', b'{"cmd":null}', b'{"cmd":"ping","id":01}', b'{"cmd":"ping","id":1}x',
                         b'{"id":2,"cmd":"ping","id":1}', b'{"id":1,"cmd":"echo \\ud800"}',
                         b'{"id":2,"cmd":"echo \xff"}', b'\0', b'X' * 1600000):
                s.sendall(data + b'\n')
                assert not json.loads(r.readline())['ok']
            result = ask(s, r, 'batch ["echo a","echo","ping","quit","batch []","lab.step 2"]')['result']
            assert result == [dict(ok=True, result='a'), dict(ok=False, error='need "one"\nargument'),
                              dict(ok=True, result='pong'), *[dict(ok=False, error='Run separately')]*3]
            if level == 3:
                def run(lines):
                    return ask(s, r, 'batch ' + json.dumps(lines))['result']

                held = run(['pad.hold A 1', 'pad.stick R -1 1 1', 'sample'])
                assert held[-1]['result'] == [3, 0, 0, -32767, 32767]
                assert ask(s, r, 'sample')['result'] == [2, 0, 0, 0, 0]
                assert not ask(s, r, 'pad.stick R nan 0 1')['ok']
                assert not ask(s, r, 'pad.hold A 0')['ok']
                assert run(['pad.hold A 1800', 'pad.clear', 'sample'])[-1]['result'][0] == 2
                a, b = connect(port)
                with a, b:
                    assert ask(a, b, 'pad.hold A 1800')['ok']
                    assert ask(s, r, 'sample')['result'][0] == 3
                for _ in range(100):
                    if ask(s, r, 'sample')['result'][0] == 2:
                        break
                else:
                    raise AssertionError('button stuck after disconnect')
            if level == 1:
                commands = ['echo ' + 'a'*240]*1024
                assert len(ask(s, r, 'batch ' + json.dumps(commands))['result']) == 1024
                assert not ask(s, r, 'batch ' + json.dumps(['ping']*1025))['ok']
                many = ask(s, r, 'batch ' + json.dumps(['big']*140 + ['ping']))['result']
                assert many[0]['ok'] and not many[-2]['ok'] and many[-1]['result'] == 'pong'
            assert ask(t, u, 'quit')['ok']
            assert p.wait(5) == 0
    finally:
        if p.poll() is None:
            p.kill()
            p.wait()


def main():
    with tempfile.TemporaryDirectory() as tmp:
        path = Path(tmp)
        exe = path / ('console.exe' if os.name == 'nt' else 'console')
        src = path / 'harness.c'
        src.write_text(HARNESS)
        cmd = shlex.split(os.getenv('CC', 'clang')) + shlex.split(os.getenv('CFLAGS', ''))
        cmd += ['-std=gnu11', '-pthread', '-DCONSOLE_TEST', '-Iruntime', str(src),
                'runtime/console.c', 'runtime/console_bridge.c', 'runtime/console_pad.c', '-o', str(exe)]
        if os.name == 'nt':
            cmd += ['-lws2_32']
        subprocess.run(cmd, cwd=ROOT, check=True)
        env = os.environ.copy()
        env.pop('CEUS_BRIDGE_PORT', None)
        env.pop('CEUS_DEV', None)
        assert not subprocess.run([exe, '3', 'off'], env=env, capture_output=True, check=True).stderr
        for level in (1, 2, 3):
            check(exe, level)
    print('Console registry, queue, levels, JSON, batch limits and loopback clients OK')


if __name__ == '__main__':
    main()
