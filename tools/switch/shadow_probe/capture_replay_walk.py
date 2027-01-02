#!/usr/bin/env python3
"""Capture a shadowprobe while replaying outset_flicker2 at a fixed input read.

Arms at input read >= --read (default 735), captures --frames consecutive frames, waits for
the replay to move a few reads past the arm point, cancels it and fetches shadowprobe.bin into
build/probe_walk_<tag>.bin. Also dumps shadowtrace rows to build/trace_walk_<tag>.txt.

  tools/switch/shadow_probe/capture_replay_walk.py TAG [--frames 2] [--interval 1]
                                         [--read 735] [--wind 0|1] [--host HOST]
Requires outset_flicker2.{wwstate,input,camera,info} in sdmc:/switch/wwhd/replays/ (copy them
from tools/switch/shadow_probe/ with wwhd_debug.py put when the SD card lacks them).
"""
import argparse
import os
import re
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
TOOLS = os.path.dirname(HERE)
ROOT = os.path.dirname(os.path.dirname(TOOLS))
sys.path.insert(0, TOOLS)
from wwhd_debug import Conn, default_host  # noqa: E402

DIAGS = ['normal', 'noblur', 'nofootprint', 'biasconst', 'nocrossfade']


def main():
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('tag')
    ap.add_argument('--frames', type=int, default=2)
    ap.add_argument('--interval', type=int, default=1)
    ap.add_argument('--read', type=int, default=735)
    ap.add_argument('--wind', choices=('0', '1', 'keep'), default='keep')
    ap.add_argument('--host', default=default_host())
    ap.add_argument('--port', type=int, default=6543)
    a = ap.parse_args()

    os.makedirs(os.path.join(ROOT, 'build'), exist_ok=True)
    c = Conn(a.host, a.port, timeout=120)
    try:
        for name in DIAGS:
            c.command('shadowdiag', name, '0')
        if a.wind != 'keep':
            c.command('wind', a.wind)
        time.sleep(2.0)
        c.command('shadowtrace', 'off')
        c.command('shadowtrace', 'on')
        c.command('shadowtrace', 'clear')
        print(c.command('replay', 'play', 'outset_flicker2').decode().strip())
        t0 = time.time()
        armed = 0
        for _ in range(10000):
            st = c.command('replay', 'status').decode().strip()
            m = re.search(r'playing, (\d+)/(\d+)', st)
            if m and int(m.group(1)) >= a.read and not armed:
                print('arm at read', m.group(1), 'time %.1f' % (time.time() - t0))
                print(c.command('shadowprobe', 'capture', str(a.frames), str(a.interval)).decode().strip())
                armed = int(m.group(1))
            if armed and m and int(m.group(1)) >= armed + 8:
                print('cancel at', m.group(1))
                c.command('replay', 'cancel')
                break
            if 'done' in st:
                print('done early')
                break
            if time.time() - t0 > 120:
                print('timeout; cancel')
                c.command('replay', 'cancel')
                break
            time.sleep(0.005)
        time.sleep(8.0)
        trace = os.path.join(ROOT, 'build', 'trace_walk_' + a.tag + '.txt')
        with open(trace, 'wb') as f:
            f.write(c.command('shadowtrace', 'dump'))
        c.command('shadowtrace', 'off')
        data = c.command('get', 'shadowprobe.bin')
        path = os.path.join(ROOT, 'build', 'probe_walk_' + a.tag + '.bin')
        with open(path, 'wb') as f:
            f.write(data)
        print('fetched', a.tag, len(data), '->', path)
    finally:
        for name in DIAGS:
            c.command('shadowdiag', name, '0')
        c.close()


if __name__ == '__main__':
    main()
