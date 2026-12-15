#!/usr/bin/env python3
"""The board's screen as a PNG, through tools/board/capture.py (needs the serial reader; bin/figos-board shot starts it).
   tools/board/shot.py [out.png] [--fb] [--send "CONSOLE LINE"] [--wait S]
Prints the path, and on stderr what the picture is and how long it took."""
import argparse, os, sys, time
import capture                       # (never `serial`: this folder's serial.py is the reader)

ap = argparse.ArgumentParser()
ap.add_argument('out', nargs='?', default='board-shot.png')
ap.add_argument('--fb', action='store_true', help='a whole frame drawn for the shot, not what was sent to the panel')
ap.add_argument('--send', default=None, help='a console line sent before the shot')
ap.add_argument('--wait', type=float, default=0)
a = ap.parse_args()
D = os.path.expanduser(os.environ.get('FIGOS_BOARD_DIR') or '~/.figos/board')
if not os.path.exists(f'{D}/serial.pid'): sys.exit('start the serial reader first: bin/figos-board serial')
try:
    if a.send: capture.boards.exchange(D, a.send)
    time.sleep(a.wait)
    t0 = time.time()
    pic = capture.shot(D, 'fb' if a.fb else 'panel')
except capture.boards.BoardError as e:
    sys.exit(f'figos-board: {e}')
capture.write_png(a.out, pic.rows)
print(a.out)
print(f'{pic.source}, {time.time() - t0:.2f} s', file=sys.stderr)
