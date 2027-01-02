#!/usr/bin/env python3
"""Replay walkpose to reach the fixed idle pose, then capture a shadowprobe there.

  tools/switch/shadow_probe/capture_walkpose.py TAG [--frames 4] [--interval 1]
                                         [--wind 0|1|keep] [--host HOST]
Writes build/probe_walkpose_<tag>.bin. The replay loads the portable state, feeds its input
reads and ends at the walkpose; the probe is captured 2 s after the replay reports done.
"""
import argparse
import os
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
    ap.add_argument('--frames', type=int, default=4)
    ap.add_argument('--interval', type=int, default=1)
    ap.add_argument('--wind', choices=('0', '1', 'keep'), default='1')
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
        print(c.command('replay', 'play', 'walkpose').decode().strip())
        t0 = time.time()
        while time.time() - t0 < 20:
            st = c.command('replay', 'status').decode().strip()
            if 'done' in st:
                print('done', st)
                break
            time.sleep(0.02)
        time.sleep(2.0)
        print(c.command('info').decode().strip())
        print(c.command('shadowprobe', 'capture', str(a.frames), str(a.interval)).decode().strip())
        time.sleep(8.0)
        data = c.command('get', 'shadowprobe.bin')
        path = os.path.join(ROOT, 'build', 'probe_walkpose_' + a.tag + '.bin')
        with open(path, 'wb') as f:
            f.write(data)
        print('fetched', a.tag, len(data), '->', path)
    finally:
        for name in DIAGS:
            c.command('shadowdiag', name, '0')
        c.close()


if __name__ == '__main__':
    main()
