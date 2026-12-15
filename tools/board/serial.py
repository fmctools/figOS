#!/usr/bin/env python3
"""One process that owns the ESP32 board's USB serial port for as long as it runs.

Opening and closing the ESP32-S3's built-in USB serial over and over while the board prints left it unreachable on
macOS (no output, and the flasher couldn't reset it) until the cable was pulled. So this opens it once: everything the
board prints is appended to serial.log in FIGOS_BOARD_DIR, and lines sent to serial.in are sent to the board
(serial.in is a FIFO on macOS and Linux; on Windows, which has no FIFOs, a file naming the localhost port the reader
listens on: tools/board/boards.py, Inbox). Stop it (its pid is in serial.pid) before flashing; tools/board/flash.py
does that.

The files live in FIGOS_BOARD_DIR (default ~/.figos/board): serial.log, serial.in, serial.pid.

  bin/figos-board serial                  start it (or: tools/board/serial.py &); FIGOS_PORT: its port
  echo "info" > ~/.figos/board/serial.in  (macOS, Linux; anywhere: bin/figos dev --target board …)
  tail -f ~/.figos/board/serial.log       (Windows: Get-Content -Wait ~/.figos/board/serial.log)
"""
import importlib.util, os, signal, subprocess, sys, time
# this file is serial.py: without its own folder on the path, `import serial` is pyserial, not this script again (which
# left the reader looping in opened() without ever opening the port)
_here = os.path.dirname(os.path.abspath(__file__))
sys.path = [p for p in sys.path if os.path.abspath(p or os.curdir) != _here]
import serial
_spec = importlib.util.spec_from_file_location('figos_boards', os.path.join(_here, 'boards.py'))
boards = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(boards)

D = os.path.expanduser(os.environ.get('FIGOS_BOARD_DIR') or '~/.figos/board')
os.makedirs(D, exist_ok=True)
if os.path.realpath(boards.owner_dir(D)) != os.path.realpath(D): sys.exit(0)   # a reader for another folder runs: it's the one
os.makedirs(os.path.dirname(boards.OWNER), exist_ok=True)
open(boards.OWNER, 'w').write(D)
LOG, FIFO, PID = f'{D}/serial.log', f'{D}/serial.in', f'{D}/serial.pid'
open(f'{D}/serial.port', 'w').write(os.environ.get('FIGOS_PORT', ''))   # (owner_dir: a reader per port)
open(PID, 'w').write(str(os.getpid()))
signal.signal(signal.SIGTERM, lambda *_: sys.exit(0))

def port():
    """FIGOS_PORT, or the only board on USB. With several and none named it waits: it never takes the first."""
    try: return boards.pick()
    except boards.BoardError: return None

def opened():
    while True:
        p = port()
        if p:
            try:
                s = serial.Serial()
                # (Windows: a read waits up to 20 ms, set once: every change of timeout reconfigures the port there)
                s.port, s.baudrate, s.timeout = p, 115200, (0.02 if boards.WIN else 0)
                # USB-Serial-JTAG resets the chip on RTS and DTR's edges, and an open raises both: asking for them low
                # reset the board at every open, and with it a safe-mode boot or a crash's reset reason. Both stay as the
                # open leaves them, high, for as long as the reader runs.
                s.open()
                open(f'{D}/serial.port', 'w').write(p)
                return s
            except Exception:
                pass
        time.sleep(0.5)

inbox = boards.Inbox(FIFO)
# the log kept under 64 MB: a bigger one becomes serial.log.1 when the reader starts (every shot adds ~100 KB to it;
# one left alone grew to 500 MB). Tools mark the log's size before each command, so it's only moved at start.
try:
    if os.path.getsize(LOG) > 64 << 20: os.replace(LOG, LOG + '.1')
except OSError: pass
log = open(LOG, 'ab', buffering=0)
s = opened()
log.write(f'\n--- serial open {time.strftime("%H:%M:%S")} ---\n'.encode())
pending = b''
asked, kicked = 0, 0                              # a command waiting for an answer since; the last USB reset


def kick():
    """Mac: a command unanswered for 4 s: the serial channel is dead while the firmware runs (design/os/foundation.md,
    "Recovering a board over USB"). A USB reset from the host brings it back without touching the chip."""
    here = os.path.dirname(os.path.abspath(__file__))
    exe = f'{D}/usb-reenumerate'
    if not os.path.exists(exe):
        subprocess.run(['clang', '-framework', 'IOKit', '-framework', 'CoreFoundation', f'{here}/usb-reenumerate.c', '-o', exe], capture_output=True)
    if os.path.exists(exe): subprocess.run([exe], capture_output=True)


def board_bytes():
    """What the board printed since the last call, waiting up to 0.5 s when there's nothing from it or the inbox."""
    if boards.WIN:
        # (a COM port can't be select()ed: a read that waits up to 20 ms, then the inbox)
        return s.read(s.in_waiting or 1)
    import select
    r, _, _ = select.select([s.fileno(), inbox.fileno()], [], [], 0.5)
    return s.read(65536) if s.fileno() in r else b''


clockAt = 0.0                                     # the computer's time sent to the board (`clock`: it may have no RTC)


def local_tz():
    """The computer's time zone in POSIX form ("PST8PDT,M3.2.0,M11.1.0"): the last line of the tz database file
    /etc/localtime points to (TZif 2 and later end with it); None where there's none (Windows)."""
    try:
        d = open('/etc/localtime', 'rb').read()
        if d[:4] != b'TZif' or d[4:5] < b'2': return None
        tz = d.rstrip(b'\n').rsplit(b'\n', 1)[-1].decode('ascii')
        return tz if 0 < len(tz) < 48 and ' ' not in tz and (tz[0].isalpha() or tz[0] == '<') else None
    except (OSError, UnicodeDecodeError):
        return None


def send_clock():
    global clockAt
    clockAt = time.time()
    if os.environ.get('FIGOS_SEND_CLOCK') == '0': return   # (to see the board's own time: "Time not set", a time by hand)
    tz = local_tz()
    try: s.write(f'clock {int(time.time())}{" " + tz if tz else ""}\n'.encode()); s.flush()
    except Exception: pass


try:
    send_clock()
    while True:
        try:
            data = board_bytes()
            if data: log.write(data); asked = 0
            # the board (re)booted, or ten minutes passed: its clock again
            if (data and b'figos: up:' in data) or time.time() - clockAt > 600: send_clock()
            cmd = inbox.read()
            if cmd:
                s.write(cmd); s.flush()
                asked = asked or time.time()
            if asked and time.time() - asked > 4 and time.time() - kicked > 30 and sys.platform == 'darwin':
                asked, kicked = 0, time.time()
                log.write(f'\n--- serial silent {time.strftime("%H:%M:%S")}: USB reset from the Mac ---\n'.encode())
                s.close(); kick(); time.sleep(3)
                s = opened()
                log.write(f'\n--- serial open {time.strftime("%H:%M:%S")} ---\n'.encode())
        except (OSError, serial.SerialException):
            # the board went away (unplugged, reset into the flasher): wait for it and open it again
            try: s.close()
            except Exception: pass
            log.write(f'\n--- serial lost {time.strftime("%H:%M:%S")} ---\n'.encode())
            s = opened()
            log.write(f'\n--- serial open {time.strftime("%H:%M:%S")} ---\n'.encode())
            send_clock()                          # (another board, or the same one moved here from another computer)
finally:
    try: inbox.close()
    except Exception: pass
    try: os.remove(PID)
    except Exception: pass
