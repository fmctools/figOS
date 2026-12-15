#!/usr/bin/env python3
"""The simulator's control socket (src/sim.c), on macOS, Linux and Windows: a second simulator on the same socket stops
with the reason and leaves the first one's socket working; a stale socket file is replaced; quit removes the file; on
Windows a file that names another process is left alone at quit.
  test_sim_socket.py FIGOS_HOST   (make test runs it)"""
import os
import shutil
import subprocess
import sys
import tempfile
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, '..', 'board'))
import boards  # noqa: E402  (ctl_connect: a Unix socket, or on Windows the file's TCP port)

WIN = os.name == 'nt'
fails = 0


def check(ok, what):
    global fails
    print(('ok   ' if ok else 'FAIL ') + what)
    if not ok: fails += 1


def start(host, out, sock):
    return subprocess.Popen([host, 'sim', '--out', out, '--sim-opt', 'headless', '--sim-opt', f'socket={sock}'],
                            stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)


def wait_ready(p, timeout=20):
    """The simulator's output up to its "sim: running" line, or None when it exits or the time runs out first."""
    seen = []
    end = time.time() + timeout
    while time.time() < end:
        line = p.stdout.readline()
        if not line:
            if p.poll() is not None: return None
            continue
        seen.append(line)
        if line.startswith('sim: running'): return ''.join(seen)
    return None


def send(sock, line):
    s = boards.ctl_connect(sock, 5)
    try:
        s.sendall((line + '\n').encode())
        got = b''
        while not got.endswith(b'\n.\n'):
            k = s.recv(4096)
            if not k: break
            got += k
        return got.decode(errors='replace')
    finally:
        s.close()


def quit_and_wait(p, sock):
    try: send(sock, 'quit')
    except OSError: pass
    try: p.wait(10)
    except subprocess.TimeoutExpired:
        p.kill(); p.wait()
        return False
    return True


def main():
    host = os.path.abspath(sys.argv[1])
    # (a short folder: a Unix socket's path is at most 103 bytes)
    d = tempfile.mkdtemp(prefix='figos-sock-', dir=None if WIN else '/tmp')
    sock = os.path.join(d, 's.sock')
    first = second = None
    try:
        if WIN:   # a file left by a simulator that's gone (a port nothing answers on): the next one replaces it
            open(sock, 'w').write('tcp 1 0\n')
        first = start(host, os.path.join(d, 'a'), sock)
        check(wait_ready(first) is not None, 'a simulator starts' + (' over a stale socket file' if WIN else ''))
        second = start(host, os.path.join(d, 'b'), sock)
        try: out, _ = second.communicate(timeout=20)
        except subprocess.TimeoutExpired:
            second.kill(); out, _ = second.communicate()
        check(second.returncode == 2 and 'another simulator answers on' in out,
              f'a second simulator on the same socket stops with the reason (exit {second.returncode})')
        r = send(sock, 'info')
        check(r.startswith('ok'), 'the first simulator still answers on its socket')
        if WIN:
            mine = open(sock).read().split()
            check(len(mine) == 3 and mine[0] == 'tcp' and mine[2] == str(first.pid), 'the socket file names its port and this process')
        check(quit_and_wait(first, sock), 'quit stops it')
        check(not os.path.exists(sock), 'quit removes the socket file')
        if WIN:   # again, with the file replaced after it started: quit leaves the other file
            first = start(host, os.path.join(d, 'c'), sock)
            check(wait_ready(first) is not None, 'a simulator starts again')
            s = boards.ctl_connect(sock, 5)   # (connected before the file changes)
            open(sock, 'w').write('tcp 1 1\n')
            s.sendall(b'quit\n')
            try: first.wait(10)
            except subprocess.TimeoutExpired: first.kill(); first.wait()
            s.close()
            check(os.path.exists(sock) and open(sock).read() == 'tcp 1 1\n', "quit leaves a socket file that isn't its own")
    finally:
        for p in (first, second):
            if p and p.poll() is None: p.kill(); p.wait()
        shutil.rmtree(d, ignore_errors=True)
    print('== PASS' if not fails else f'== FAIL ({fails})')
    return 1 if fails else 0


if __name__ == '__main__':
    sys.exit(main())
